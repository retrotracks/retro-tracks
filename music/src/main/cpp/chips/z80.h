// The Z80 as the Master System, Game Gear, SG-1000 (sms.cpp) and the Genesis's sound processor (genesis.cpp) have it.
// `host` is the machine around it: get / put / in / out, interrupt() and lines() (its picture's lines, every
// M::kZ80Line clocks), push(), z80Still() (no interrupts), wild (a count), and, for watching, functionAt / ramHere / ramAt /
// cartridgeAt / soundAt / soundPort / timeOf / registersTo / mapperNow; `s` the processor's
// registers (any struct with the names used here). M::kZ80Rest: where the program "rests" between two calls by hand.
#pragma once

#include "watch.h"

#include <algorithm>
#include <cstdint>
#include <utility>

namespace gamemusic {
namespace z80 {

constexpr uint8_t S = 0x80, Z = 0x40, H = 0x10, P = 0x04, N = 0x02, C = 0x01;

inline bool even(uint8_t v) {
  v ^= uint8_t(v >> 4), v ^= uint8_t(v >> 2), v ^= uint8_t(v >> 1);
  return !(v & 1);
}
inline uint8_t szp(uint8_t v) { return uint8_t((v & 0xA8) | (v ? 0 : Z) | (even(v) ? P : 0)); }

template <class M, class R, class W>
void run(M& host, R& s, uint64_t until, W* watch) {
  auto enter = [&](bool interrupt) {
    if (watch) {
      uint8_t r[kRegisters];
      host.registersTo(r);
      watch->now = host.timeOf(s.clock);
      watch->enter(host.functionAt(s.pc), s.sp, interrupt, r, host.mapperNow());
    }
  };
  auto jumped = [&] {
    if (watch) {
      uint8_t r[kRegisters];
      host.registersTo(r);
      watch->now = host.timeOf(s.clock);
      watch->jump(host.functionAt(s.pc), s.sp, r, host.mapperNow());
    }
  };
  auto rd = [&](uint16_t a) -> uint8_t {
    if (watch) {
      if (host.ramHere(a)) watch->read(host.ramAt(a));
      else watch->cartridge(host.cartridgeAt(a));
    }
    host.wild += a < 0x100;  // (where the program and its interrupts begin)
    return host.get(a);
  };
  auto wr = [&](uint16_t a, uint8_t v) {
    if (watch && host.ramHere(a)) {
      watch->now = host.timeOf(s.clock);
      watch->write(host.ramAt(a), v);
    } else if (watch && host.soundAt(a, v)) {
      watch->now = host.timeOf(s.clock), watch->sound();
    }
    host.put(a, v);
  };
  auto rd16 = [&](uint16_t a) -> uint16_t { return uint16_t(rd(a) | rd(uint16_t(a + 1)) << 8); };
  auto wr16 = [&](uint16_t a, uint16_t v) { wr(a, uint8_t(v)), wr(uint16_t(a + 1), uint8_t(v >> 8)); };
  auto fetch = [&]() -> uint8_t { return host.get(s.pc++); };
  // (Capcom's Kabuki processor reads its instructions scrambled another way than their numbers.)
  auto instruction = [&]() -> uint8_t {
    if constexpr (requires { host.instruction(s.pc); }) return host.instruction(s.pc++);
    else return host.get(s.pc++);
  };
  auto word = [&]() -> uint16_t {
    const uint16_t v = uint16_t(host.get(s.pc) | host.get(uint16_t(s.pc + 1)) << 8);
    s.pc = uint16_t(s.pc + 2);
    return v;
  };
  auto pop = [&]() -> uint16_t {
    const uint16_t v = uint16_t(host.get(s.sp) | host.get(uint16_t(s.sp + 1)) << 8);
    s.sp = uint16_t(s.sp + 2);
    return v;
  };
  // (Some boards look at the upper half of a port's number, too.)
  auto from = [&](uint8_t port, uint8_t high) -> uint8_t {
    if constexpr (requires { host.in(port, high); }) return host.in(port, high);
    else return host.in(port);
  };
  auto refresh = [&] { s.r = uint8_t((s.r & 0x80) | ((s.r + 1) & 0x7F)); };
  auto BC = [&] { return uint16_t(s.b << 8 | s.c); };
  auto DE = [&] { return uint16_t(s.d << 8 | s.e); };
  auto HL = [&] { return uint16_t(s.h << 8 | s.l); };
  auto setBC = [&](uint16_t v) { s.b = uint8_t(v >> 8), s.c = uint8_t(v); };
  auto setDE = [&](uint16_t v) { s.d = uint8_t(v >> 8), s.e = uint8_t(v); };
  auto setHL = [&](uint16_t v) { s.h = uint8_t(v >> 8), s.l = uint8_t(v); };
  // m: 0 = HL, 1 = IX, 2 = IY (after a DD / FD in front).
  auto HLx = [&](int m) -> uint16_t { return m == 0 ? HL() : m == 1 ? s.ix : s.iy; };
  auto setHLx = [&](int m, uint16_t v) {
    if (m == 0) setHL(v);
    else if (m == 1) s.ix = v;
    else s.iy = v;
  };
  auto setSP = [&](uint16_t v) {
    if (watch) watch->switched(s.sp, v);
    s.sp = v;
  };
  auto getRR = [&](int i, int m) -> uint16_t { return i == 0 ? BC() : i == 1 ? DE() : i == 2 ? HLx(m) : s.sp; };
  auto setRR = [&](int i, int m, uint16_t v) {
    if (i == 0) setBC(v);
    else if (i == 1) setDE(v);
    else if (i == 2) setHLx(m, v);
    else setSP(v);
  };
  // A register by its number (6, the place in memory, is handled by the caller); with m, H and L are the index's halves.
  auto getR = [&](int i, int m) -> uint8_t {
    switch (i) {
      case 0: return s.b; case 1: return s.c; case 2: return s.d; case 3: return s.e;
      case 4: return m == 0 ? s.h : uint8_t((m == 1 ? s.ix : s.iy) >> 8);
      case 5: return m == 0 ? s.l : uint8_t(m == 1 ? s.ix : s.iy);
      default: return s.a;
    }
  };
  auto setR = [&](int i, int m, uint8_t v) {
    switch (i) {
      case 0: s.b = v; break; case 1: s.c = v; break; case 2: s.d = v; break; case 3: s.e = v; break;
      case 4: if (m == 0) s.h = v; else if (m == 1) s.ix = uint16_t((s.ix & 0xFF) | v << 8); else s.iy = uint16_t((s.iy & 0xFF) | v << 8); break;
      case 5: if (m == 0) s.l = v; else if (m == 1) s.ix = uint16_t((s.ix & 0xFF00) | v); else s.iy = uint16_t((s.iy & 0xFF00) | v); break;
      default: s.a = v;
    }
  };
  auto cond = [&](int i) {
    switch (i) {
      case 0: return !(s.f & Z); case 1: return (s.f & Z) != 0; case 2: return !(s.f & C); case 3: return (s.f & C) != 0;
      case 4: return !(s.f & P); case 5: return (s.f & P) != 0; case 6: return !(s.f & S); default: return (s.f & S) != 0;
    }
  };
  auto add = [&](uint8_t v, int carry) {
    const int a = s.a, r = a + v + carry;
    s.f = uint8_t((r & 0xA8) | ((r & 0xFF) ? 0 : Z) | ((a ^ v ^ r) & H) | (((a ^ ~v) & (a ^ r) & 0x80) ? P : 0) | (r > 0xFF ? C : 0));
    s.a = uint8_t(r);
  };
  auto sub = [&](uint8_t v, int carry, bool compare) {
    const int a = s.a, r = a - v - carry;
    s.f = uint8_t(((compare ? v : r) & 0x28) | (r & 0x80) | ((r & 0xFF) ? 0 : Z) | ((a ^ v ^ r) & H) | (((a ^ v) & (a ^ r) & 0x80) ? P : 0) | N | (r < 0 ? C : 0));
    if (!compare) s.a = uint8_t(r);
  };
  auto alu = [&](int op, uint8_t v) {
    switch (op) {
      case 0: add(v, 0); break;
      case 1: add(v, s.f & C); break;
      case 2: sub(v, 0, false); break;
      case 3: sub(v, s.f & C, false); break;
      case 4: s.a &= v, s.f = uint8_t(szp(s.a) | H); break;
      case 5: s.a ^= v, s.f = szp(s.a); break;
      case 6: s.a |= v, s.f = szp(s.a); break;
      default: sub(v, 0, true);
    }
  };
  auto inc = [&](uint8_t v) -> uint8_t {
    const uint8_t r = uint8_t(v + 1);
    s.f = uint8_t((s.f & C) | (r & 0xA8) | (r ? 0 : Z) | ((r & 15) == 0 ? H : 0) | (r == 0x80 ? P : 0));
    return r;
  };
  auto dec = [&](uint8_t v) -> uint8_t {
    const uint8_t r = uint8_t(v - 1);
    s.f = uint8_t((s.f & C) | (r & 0xA8) | (r ? 0 : Z) | ((r & 15) == 15 ? H : 0) | (r == 0x7F ? P : 0) | N);
    return r;
  };
  auto add16 = [&](uint16_t x, uint16_t y) -> uint16_t {
    const uint32_t r = uint32_t(x) + y;
    s.f = uint8_t((s.f & (S | Z | P)) | ((r >> 8) & 0x28) | (((x ^ y ^ r) >> 8) & H) | (r > 0xFFFF ? C : 0));
    return uint16_t(r);
  };
  auto adc16 = [&](uint16_t y) {
    const uint16_t x = HL();
    const uint32_t r = uint32_t(x) + y + (s.f & C);
    s.f = uint8_t(((r >> 8) & 0xA8) | ((r & 0xFFFF) ? 0 : Z) | (((x ^ y ^ r) >> 8) & H) | (((x ^ ~y) & (x ^ r) & 0x8000) ? P : 0) | (r > 0xFFFF ? C : 0));
    setHL(uint16_t(r));
  };
  auto sbc16 = [&](uint16_t y) {
    const uint16_t x = HL();
    const int32_t r = int32_t(x) - y - (s.f & C);
    s.f = uint8_t(((r >> 8) & 0xA8) | ((r & 0xFFFF) ? 0 : Z) | (((x ^ y ^ r) >> 8) & H) | (((x ^ y) & (x ^ r) & 0x8000) ? P : 0) | N | (r < 0 ? C : 0));
    setHL(uint16_t(r));
  };
  auto rot = [&](int op, uint8_t v) -> uint8_t {
    uint8_t c, r;
    switch (op) {
      case 0: c = v >> 7, r = uint8_t(v << 1 | c); break;
      case 1: c = v & 1, r = uint8_t(v >> 1 | c << 7); break;
      case 2: c = v >> 7, r = uint8_t(v << 1 | (s.f & C)); break;
      case 3: c = v & 1, r = uint8_t(v >> 1 | (s.f & C) << 7); break;
      case 4: c = v >> 7, r = uint8_t(v << 1); break;
      case 5: c = v & 1, r = uint8_t((v >> 1) | (v & 0x80)); break;
      case 6: c = v >> 7, r = uint8_t(v << 1 | 1); break;
      default: c = v & 1, r = uint8_t(v >> 1);
    }
    s.f = uint8_t(szp(r) | c);
    return r;
  };
  auto ret = [&] {
    s.pc = pop();
    if (watch) watch->left(s.sp);
  };
  auto call = [&](uint16_t to) {
    host.push(s.pc), s.pc = to;
    enter(false);
  };

  while (s.clock < until && !s.lost) {
    if (s.clock >= s.line0 + M::kZ80Line) host.lines();
    if (s.soon) --s.soon;
    if constexpr (requires { host.strike(); }) {
      // An interrupt that cannot be refused (ColecoVision).
      if (!host.z80Still() && host.strike()) {
        s.halt = false, s.iff1 = false;
        refresh();
        host.push(s.pc), s.pc = 0x66, s.clock += 11;
        enter(true);
      }
    }
    if (s.iff1 && !s.soon && !host.z80Still() && host.interrupt()) {
      s.halt = false;
      s.iff1 = s.iff2 = false;
      refresh();
      host.push(s.pc);
      if constexpr (requires { host.vector(); }) s.pc = host.vector();
      else s.pc = s.im == 2 ? uint16_t(host.get(uint16_t(s.i << 8 | 0xFF)) | host.get(uint16_t((s.i << 8 | 0xFF) + 1)) << 8) : 0x38;
      s.clock += s.im == 2 ? 19 : 13;
      enter(true);
    }
    if (s.halt || s.pc == M::kZ80Rest) {
      if (s.pc == M::kZ80Rest) s.halt = true;
      s.clock = std::max(s.clock + 1, std::min(until, s.line0 + M::kZ80Line));
      continue;
    }
    uint8_t op = instruction();
    refresh();
    int m = 0, cycles = 4;
    while (op == 0xDD || op == 0xFD) {
      m = op == 0xDD ? 1 : 2;
      cycles += 4;
      op = instruction();
      refresh();
    }
    // The place in memory of an instruction that names (HL): (IX + d) after DD / FD, its offset read now.
    auto at = [&]() -> uint16_t { return m ? uint16_t(HLx(m) + int8_t(fetch())) : HL(); };
    switch (op) {
      case 0x00: break;
      case 0x01: case 0x11: case 0x21: case 0x31: setRR(op >> 4, m, word()), cycles += 6; break;
      case 0x02: wr(BC(), s.a), cycles += 3; break;
      case 0x12: wr(DE(), s.a), cycles += 3; break;
      case 0x0A: s.a = rd(BC()), cycles += 3; break;
      case 0x1A: s.a = rd(DE()), cycles += 3; break;
      case 0x22: wr16(word(), HLx(m)), cycles += 12; break;
      case 0x2A: setHLx(m, rd16(word())), cycles += 12; break;
      case 0x32: wr(word(), s.a), cycles += 9; break;
      case 0x3A: s.a = rd(word()), cycles += 9; break;
      case 0x03: case 0x13: case 0x23: case 0x33: setRR(op >> 4, m, uint16_t(getRR(op >> 4, m) + 1)), cycles += 2; break;
      case 0x0B: case 0x1B: case 0x2B: case 0x3B: setRR(op >> 4, m, uint16_t(getRR(op >> 4, m) - 1)), cycles += 2; break;
      case 0x04: case 0x0C: case 0x14: case 0x1C: case 0x24: case 0x2C: case 0x3C: setR(op >> 3, m, inc(getR(op >> 3, m))); break;
      case 0x05: case 0x0D: case 0x15: case 0x1D: case 0x25: case 0x2D: case 0x3D: setR(op >> 3, m, dec(getR(op >> 3, m))); break;
      case 0x34: { const uint16_t a = at(); wr(a, inc(rd(a))), cycles += m ? 15 : 7; break; }
      case 0x35: { const uint16_t a = at(); wr(a, dec(rd(a))), cycles += m ? 15 : 7; break; }
      case 0x06: case 0x0E: case 0x16: case 0x1E: case 0x26: case 0x2E: case 0x3E: setR(op >> 3, m, fetch()), cycles += 3; break;
      case 0x36: { const uint16_t a = at(); wr(a, fetch()), cycles += m ? 11 : 6; break; }
      case 0x07: { const uint8_t c = s.a >> 7; s.a = uint8_t(s.a << 1 | c), s.f = uint8_t((s.f & (S | Z | P)) | (s.a & 0x28) | c); break; }
      case 0x0F: { const uint8_t c = s.a & 1; s.a = uint8_t(s.a >> 1 | c << 7), s.f = uint8_t((s.f & (S | Z | P)) | (s.a & 0x28) | c); break; }
      case 0x17: { const uint8_t c = s.a >> 7; s.a = uint8_t(s.a << 1 | (s.f & C)), s.f = uint8_t((s.f & (S | Z | P)) | (s.a & 0x28) | c); break; }
      case 0x1F: { const uint8_t c = s.a & 1; s.a = uint8_t(s.a >> 1 | (s.f & C) << 7), s.f = uint8_t((s.f & (S | Z | P)) | (s.a & 0x28) | c); break; }
      case 0x08: std::swap(s.a, s.a2), std::swap(s.f, s.f2); break;
      case 0x09: case 0x19: case 0x29: case 0x39: setHLx(m, add16(HLx(m), getRR(op >> 4, m))), cycles += 7; break;
      case 0x10: {
        const int8_t d = int8_t(fetch());
        cycles += 4;
        if (--s.b) s.pc = uint16_t(s.pc + d), cycles += 5;
        break;
      }
      case 0x18: { const int8_t d = int8_t(fetch()); s.pc = uint16_t(s.pc + d), cycles += 8; break; }
      case 0x20: case 0x28: case 0x30: case 0x38: {
        const int8_t d = int8_t(fetch());
        cycles += 3;
        if (cond((op >> 3) & 3)) s.pc = uint16_t(s.pc + d), cycles += 5;
        break;
      }
      case 0x27: {
        const uint8_t a = s.a;
        uint8_t adjust = 0;
        bool carry = s.f & C;
        if ((s.f & H) || (a & 15) > 9) adjust |= 0x06;
        if (carry || a > 0x99) adjust |= 0x60, carry = true;
        const bool minus = s.f & N;
        const uint8_t r = minus ? uint8_t(a - adjust) : uint8_t(a + adjust);
        const bool half = minus ? ((s.f & H) && (a & 15) < 6) : ((a & 15) > 9);
        s.a = r, s.f = uint8_t(szp(r) | (minus ? N : 0) | (half ? H : 0) | (carry ? C : 0));
        break;
      }
      case 0x2F: s.a = uint8_t(~s.a), s.f = uint8_t((s.f & (S | Z | P | C)) | H | N | (s.a & 0x28)); break;
      case 0x37: s.f = uint8_t((s.f & (S | Z | P)) | (s.a & 0x28) | C); break;
      case 0x3F: s.f = uint8_t(((s.f & (S | Z | P | C)) | (s.f & C ? H : 0) | (s.a & 0x28)) ^ C); break;
      case 0x76: s.halt = true; break;
      case 0xC0: case 0xC8: case 0xD0: case 0xD8: case 0xE0: case 0xE8: case 0xF0: case 0xF8:
        cycles += 1;
        if (cond((op >> 3) & 7)) ret(), cycles += 6;
        break;
      case 0xC9: ret(), cycles += 6; break;
      case 0xC1: case 0xD1: case 0xE1: setRR((op >> 4) & 3, m, pop()), cycles += 6; break;
      case 0xF1: { const uint16_t v = pop(); s.a = uint8_t(v >> 8), s.f = uint8_t(v), cycles += 6; break; }
      case 0xC5: case 0xD5: case 0xE5: host.push(getRR((op >> 4) & 3, m)), cycles += 7; break;
      case 0xF5: host.push(uint16_t(s.a << 8 | s.f)), cycles += 7; break;
      case 0xC2: case 0xCA: case 0xD2: case 0xDA: case 0xE2: case 0xEA: case 0xF2: case 0xFA: {
        const uint16_t a = word();
        cycles += 6;
        if (cond((op >> 3) & 7)) s.pc = a, jumped();
        break;
      }
      case 0xC3: s.pc = word(), cycles += 6, jumped(); break;
      case 0xE9: s.pc = HLx(m), jumped(); break;
      case 0xC4: case 0xCC: case 0xD4: case 0xDC: case 0xE4: case 0xEC: case 0xF4: case 0xFC: {
        const uint16_t a = word();
        cycles += 6;
        if (cond((op >> 3) & 7)) call(a), cycles += 7;
        break;
      }
      case 0xCD: { const uint16_t a = word(); call(a), cycles += 13; break; }
      case 0xC7: case 0xCF: case 0xD7: case 0xDF: case 0xE7: case 0xEF: case 0xF7: case 0xFF:
        // (An endless row of FF: it ran into empty space.)
        if (op == 0xFF && host.get(0x38) == 0xFF) { s.lost = true; break; }
        call(uint16_t(op & 0x38)), cycles += 7;
        break;
      case 0xC6: case 0xCE: case 0xD6: case 0xDE: case 0xE6: case 0xEE: case 0xF6: case 0xFE: alu((op >> 3) & 7, fetch()), cycles += 3; break;
      case 0xD3: { const uint8_t port = fetch(); if (watch && host.soundPort(port)) watch->now = host.timeOf(s.clock), watch->sound(); host.out(port, s.a), cycles += 7; break; }
      case 0xDB: { const uint8_t port = fetch(); s.a = from(port, s.a), cycles += 7; break; }
      case 0xD9: std::swap(s.b, s.b2), std::swap(s.c, s.c2), std::swap(s.d, s.d2), std::swap(s.e, s.e2), std::swap(s.h, s.h2), std::swap(s.l, s.l2); break;
      case 0xE3: {
        const uint16_t v = rd16(s.sp);
        wr16(s.sp, HLx(m)), setHLx(m, v), cycles += 15;
        break;
      }
      case 0xEB: { const uint16_t v = DE(); setDE(HL()), setHL(v); break; }
      case 0xF9: setSP(HLx(m)), cycles += 2; break;
      case 0xF3: s.iff1 = s.iff2 = false, s.soon = 0; break;
      case 0xFB: s.iff1 = s.iff2 = true, s.soon = 2; break;
      case 0xCB: {
        const uint16_t a = m ? at() : HL();
        const uint8_t x = m ? fetch() : instruction();
        const int i = x & 7, bit = (x >> 3) & 7;
        const bool memory = m || i == 6;
        const uint8_t v = memory ? rd(a) : getR(i, 0);
        cycles += m ? 15 : i == 6 ? 11 : 4;
        uint8_t r = v;
        if (x < 0x40) {
          r = rot(bit, v);
        } else if (x < 0x80) {
          s.f = uint8_t((s.f & C) | H | ((v & (1 << bit)) ? (bit == 7 ? S : 0) : Z | P) | ((memory ? uint8_t(a >> 8) : v) & 0x28));
          if (memory) cycles -= 3;
          break;
        } else if (x < 0xC0) {
          r = uint8_t(v & ~(1 << bit));
        } else {
          r = uint8_t(v | (1 << bit));
        }
        if (memory) wr(a, r);
        if (!memory || (m && i != 6)) setR(i, 0, r);
        break;
      }
      case 0xED: {
        const uint8_t x = instruction();
        refresh();
        cycles += 4;
        switch (x) {
          case 0x40: case 0x48: case 0x50: case 0x58: case 0x60: case 0x68: case 0x70: case 0x78: {
            const uint8_t v = from(s.c, s.b);
            s.f = uint8_t((s.f & C) | szp(v));
            if (x != 0x70) setR((x >> 3) & 7, 0, v);
            cycles += 4;
            break;
          }
          case 0x41: case 0x49: case 0x51: case 0x59: case 0x61: case 0x69: case 0x71: case 0x79:
            if (watch && host.soundPort(s.c)) watch->now = host.timeOf(s.clock), watch->sound();
            host.out(s.c, x == 0x71 ? 0 : getR((x >> 3) & 7, 0)), cycles += 4;
            break;
          case 0x42: case 0x52: case 0x62: case 0x72: sbc16(getRR((x >> 4) & 3, 0)), cycles += 7; break;
          case 0x4A: case 0x5A: case 0x6A: case 0x7A: adc16(getRR((x >> 4) & 3, 0)), cycles += 7; break;
          case 0x43: case 0x53: case 0x63: case 0x73: wr16(word(), getRR((x >> 4) & 3, 0)), cycles += 12; break;
          case 0x4B: case 0x5B: case 0x6B: case 0x7B: setRR((x >> 4) & 3, 0, rd16(word())), cycles += 12; break;
          case 0x44: case 0x4C: case 0x54: case 0x5C: case 0x64: case 0x6C: case 0x74: case 0x7C: {
            const uint8_t v = s.a;
            s.a = 0, sub(v, 0, false);
            break;
          }
          case 0x45: case 0x4D: case 0x55: case 0x5D: case 0x65: case 0x6D: case 0x75: case 0x7D: s.iff1 = s.iff2, ret(), cycles += 6; break;
          case 0x46: case 0x4E: case 0x66: case 0x6E: s.im = 0; break;
          case 0x56: case 0x76: s.im = 1; break;
          case 0x5E: case 0x7E: s.im = 2; break;
          case 0x47: s.i = s.a, cycles += 1; break;
          case 0x4F: s.r = s.a, cycles += 1; break;
          case 0x57: s.a = s.i, s.f = uint8_t((s.f & C) | (s.a & 0xA8) | (s.a ? 0 : Z) | (s.iff2 ? P : 0)), cycles += 1; break;
          case 0x5F: s.a = s.r, s.f = uint8_t((s.f & C) | (s.a & 0xA8) | (s.a ? 0 : Z) | (s.iff2 ? P : 0)), cycles += 1; break;
          case 0x67: {
            const uint8_t v = rd(HL());
            wr(HL(), uint8_t(s.a << 4 | v >> 4)), s.a = uint8_t((s.a & 0xF0) | (v & 15));
            s.f = uint8_t((s.f & C) | szp(s.a)), cycles += 10;
            break;
          }
          case 0x6F: {
            const uint8_t v = rd(HL());
            wr(HL(), uint8_t(v << 4 | (s.a & 15))), s.a = uint8_t((s.a & 0xF0) | v >> 4);
            s.f = uint8_t((s.f & C) | szp(s.a)), cycles += 10;
            break;
          }
          case 0xA0: case 0xA8: case 0xB0: case 0xB8: {
            const uint8_t v = rd(HL());
            wr(DE(), v);
            const int step = x & 8 ? -1 : 1;
            setHL(uint16_t(HL() + step)), setDE(uint16_t(DE() + step)), setBC(uint16_t(BC() - 1));
            const uint8_t n = uint8_t(v + s.a);
            s.f = uint8_t((s.f & (S | Z | C)) | (BC() ? P : 0) | (n & 0x08) | (n & 0x02 ? 0x20 : 0));
            cycles += 8;
            if ((x & 0x10) && BC()) s.pc = uint16_t(s.pc - 2), cycles += 5;
            break;
          }
          case 0xA1: case 0xA9: case 0xB1: case 0xB9: {
            const uint8_t v = rd(HL());
            const int r = s.a - v;
            setHL(uint16_t(HL() + (x & 8 ? -1 : 1))), setBC(uint16_t(BC() - 1));
            s.f = uint8_t((s.f & C) | (r & 0x80) | ((r & 0xFF) ? 0 : Z) | ((s.a ^ v ^ r) & H) | (BC() ? P : 0) | N);
            cycles += 8;
            if ((x & 0x10) && BC() && (r & 0xFF)) s.pc = uint16_t(s.pc - 2), cycles += 5;
            break;
          }
          case 0xA2: case 0xAA: case 0xB2: case 0xBA: {
            wr(HL(), from(s.c, s.b));
            setHL(uint16_t(HL() + (x & 8 ? -1 : 1))), s.b = uint8_t(s.b - 1);
            s.f = uint8_t((s.f & C) | (s.b ? 0 : Z) | N);
            cycles += 8;
            if ((x & 0x10) && s.b) s.pc = uint16_t(s.pc - 2), cycles += 5;
            break;
          }
          case 0xA3: case 0xAB: case 0xB3: case 0xBB: {
            const uint8_t v = rd(HL());
            s.b = uint8_t(s.b - 1);
            if (watch && host.soundPort(s.c)) watch->now = host.timeOf(s.clock), watch->sound();
            host.out(s.c, v);
            setHL(uint16_t(HL() + (x & 8 ? -1 : 1)));
            s.f = uint8_t((s.f & C) | (s.b ? 0 : Z) | N);
            cycles += 8;
            if ((x & 0x10) && s.b) s.pc = uint16_t(s.pc - 2), cycles += 5;
            break;
          }
          default: break;  // (does nothing)
        }
        break;
      }
      default:
        if (op >= 0x40 && op < 0x80) {
          const int to = (op >> 3) & 7, from = op & 7;
          if (from == 6) setR(to, 0, rd(at())), cycles += m ? 11 : 3;
          else if (to == 6) wr(at(), getR(from, 0)), cycles += m ? 11 : 3;
          else setR(to, m, getR(from, m));
        } else if (op >= 0x80 && op < 0xC0) {
          if ((op & 7) == 6) alu((op >> 3) & 7, rd(at())), cycles += m ? 11 : 3;
          else alu((op >> 3) & 7, getR(op & 7, m));
        }
    }
    s.clock += uint64_t(cycles);
  }
}

} // namespace z80
} // namespace gamemusic
