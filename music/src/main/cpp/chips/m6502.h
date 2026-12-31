// The 6502 as Atari's and Commodore's machines have it (atari.cpp, commodore.cpp); the NES keeps its own (nes.cpp).
// `host` is the machine around it: get / put, events() (called once the clock has reached s.event), nmi() (one waits: takes
// it), irq() (the line is down), still() (no interrupts), slow(address) (clocks an access costs on top), wild (a count), and,
// for watching, functionAt / ramHere / ramAt / cartridgeAt / soundAt / mapperNow; `s` the processor's registers (any struct
// with the names used here). M::kRest: where the program "rests" between two calls by hand; M::kCmos: a 65C02; M::kExact: every
// clock counts, and the chips notice that an instruction that changes a place writes to it twice.
#pragma once

#include "watch.h"

#include <algorithm>
#include <cstdint>

namespace gamemusic {
namespace m6502 {

constexpr uint8_t kClocks[256] = {
    7, 6, 2, 8, 3, 3, 5, 5, 3, 2, 2, 2, 4, 4, 6, 6, 2, 5, 2, 8, 4, 4, 6, 6, 2, 4, 2, 7, 4, 4, 7, 7,
    6, 6, 2, 8, 3, 3, 5, 5, 4, 2, 2, 2, 4, 4, 6, 6, 2, 5, 2, 8, 4, 4, 6, 6, 2, 4, 2, 7, 4, 4, 7, 7,
    6, 6, 2, 8, 3, 3, 5, 5, 3, 2, 2, 2, 3, 4, 6, 6, 2, 5, 2, 8, 4, 4, 6, 6, 2, 4, 2, 7, 4, 4, 7, 7,
    6, 6, 2, 8, 3, 3, 5, 5, 4, 2, 2, 2, 5, 4, 6, 6, 2, 5, 2, 8, 4, 4, 6, 6, 2, 4, 2, 7, 4, 4, 7, 7,
    2, 6, 2, 6, 3, 3, 3, 3, 2, 2, 2, 2, 4, 4, 4, 4, 2, 6, 2, 6, 4, 4, 4, 4, 2, 5, 2, 5, 5, 5, 5, 5,
    2, 6, 2, 6, 3, 3, 3, 3, 2, 2, 2, 2, 4, 4, 4, 4, 2, 5, 2, 5, 4, 4, 4, 4, 2, 4, 2, 4, 4, 4, 4, 4,
    2, 6, 2, 8, 3, 3, 5, 5, 2, 2, 2, 2, 4, 4, 6, 6, 2, 5, 2, 8, 4, 4, 6, 6, 2, 4, 2, 7, 4, 4, 7, 7,
    2, 6, 2, 8, 3, 3, 5, 5, 2, 2, 2, 2, 4, 4, 6, 6, 2, 5, 2, 8, 4, 4, 6, 6, 2, 4, 2, 7, 4, 4, 7, 7};

template <class M, class R, class W>
void run(M& host, R& s, uint64_t until, W* watch) {
  constexpr bool cmos = M::kCmos;
  auto stack = [&] { return uint32_t(0x100 | s.sp); };
  auto tell = [&](int how) {
    if (!watch) return;
    const uint8_t r[kRegisters] = {s.a, s.x, s.y};
    watch->now = s.clock;
    if (how == 2) watch->jump(host.functionAt(s.pc), stack(), r, host.mapperNow());
    else watch->enter(host.functionAt(s.pc), stack(), how == 1, r, host.mapperNow());
  };
  auto rd = [&](uint16_t a) -> uint8_t {
    if (watch) {
      if (host.ramHere(a)) watch->read(host.ramAt(a));
      if (!host.ramHere(a) || M::kProgramInRam) watch->cartridge(host.cartridgeAt(a));
    }
    s.clock += host.slow(a);
    return host.get(a);
  };
  auto wr = [&](uint16_t a, uint8_t v) {
    if (watch) {
      watch->now = s.clock;
      if (host.ramHere(a)) watch->write(host.ramAt(a), v);
      else if (host.soundAt(a, v)) watch->sound();
    }
    s.clock += host.slow(a);
    host.put(a, v);
  };
  auto fetch = [&]() -> uint8_t { return host.get(s.pc++); };
  auto word = [&]() -> uint16_t {
    const uint16_t v = uint16_t(host.get(s.pc) | host.get(uint16_t(s.pc + 1)) << 8);
    s.pc = uint16_t(s.pc + 2);
    return v;
  };
  auto push = [&](uint8_t v) { host.put(uint16_t(0x100 | s.sp), v), --s.sp; };
  auto pop = [&]() -> uint8_t { return ++s.sp, host.get(uint16_t(0x100 | s.sp)); };
  auto pair = [&](uint8_t z) { const uint8_t low = rd(z); return uint16_t(low | rd(uint8_t(z + 1)) << 8); };
  auto nz = [&](uint8_t v) { s.p = uint8_t((s.p & ~0x82) | (v & 0x80) | (v ? 0 : 2)); return v; };
  auto carry = [&](bool c) { s.p = uint8_t((s.p & ~1) | (c ? 1 : 0)); };
  auto add = [&](uint8_t v) {
    const int r = s.a + v + (s.p & 1);
    if (s.p & 8) {
      int low = (s.a & 15) + (v & 15) + (s.p & 1), high = (s.a & 0xF0) + (v & 0xF0);
      if (low > 9) low += 6;
      if (low > 15) high += 16;
      s.p = uint8_t((s.p & ~0xC3) | (high & 0x80) | (r & 0xFF ? 0 : 2) | ((~(s.a ^ v) & (s.a ^ high) & 0x80) >> 1));
      if (high > 0x90) high += 0x60;
      carry(high > 0xFF);
      s.a = uint8_t((high & 0xF0) | (low & 15));
      if (cmos) nz(s.a);
      return;
    }
    s.p = uint8_t((s.p & ~0x41) | (r > 255 ? 1 : 0) | ((~(s.a ^ v) & (s.a ^ r) & 0x80) >> 1));
    s.a = nz(uint8_t(r));
  };
  auto subtract = [&](uint8_t v) {
    if (s.p & 8) {
      const int borrow = s.p & 1 ? 0 : 1, r = s.a - v - borrow;
      int low = (s.a & 15) - (v & 15) - borrow, high = (s.a & 0xF0) - (v & 0xF0);
      if (low < 0) low -= 6, high -= 16;
      if (high < 0) high -= 0x60;
      s.p = uint8_t((s.p & ~0xC3) | (r & 0x80) | (r & 0xFF ? 0 : 2) | (((s.a ^ v) & (s.a ^ r) & 0x80) >> 1) | (r >= 0 ? 1 : 0));
      s.a = uint8_t((high & 0xF0) | (low & 15));
      if (cmos) nz(s.a);
      return;
    }
    add(uint8_t(~v));
  };
  auto compare = [&](uint8_t r, uint8_t v) { carry(r >= v), nz(uint8_t(r - v)); };
  auto interrupt = [&](uint16_t vector) {
    push(uint8_t(s.pc >> 8)), push(uint8_t(s.pc)), push(uint8_t((s.p & ~0x10) | 0x20));
    s.p |= 4;
    if (cmos) s.p &= uint8_t(~8);
    s.pc = uint16_t(host.get(vector) | host.get(uint16_t(vector + 1)) << 8);
    s.clock += 7;
    tell(1);
  };
  // Where an instruction's value lies.
  bool crossed = false;  // (into the next page, which costs a clock where the instruction only reads)
  auto where = [&](int mode) -> uint16_t {
    switch (mode) {
      case 0: return pair(uint8_t(fetch() + s.x));    // (zp,x)
      case 1: return fetch();                          // zp
      case 3: return word();                           // abs
      case 4: { const uint16_t a = pair(fetch()); crossed = (a & 0xFF) + s.y > 0xFF; return uint16_t(a + s.y); }  // (zp),y
      case 5: return uint8_t(fetch() + s.x);           // zp,x
      case 6: { const uint16_t a = word(); crossed = (a & 0xFF) + s.y > 0xFF; return uint16_t(a + s.y); }  // abs,y
      case 7: { const uint16_t a = word(); crossed = (a & 0xFF) + s.x > 0xFF; return uint16_t(a + s.x); }  // abs,x
      default: return s.pc++;                          // the next byte
    }
  };
  auto branch = [&](bool go) {
    const int8_t d = int8_t(fetch());
    if (!go) return;
    if (M::kExact && ((s.pc + d) ^ s.pc) & 0xFF00) ++s.clock;
    s.pc = uint16_t(s.pc + d), ++s.clock;
  };
  auto test = [&](uint8_t v) { s.p = uint8_t((s.p & ~0xC2) | (v & 0xC0) | (v & s.a ? 0 : 2)); };

  bool shut = false;
  while ((s.clock < until || shut) && !s.lost) {
    if (s.clock >= s.event) host.events();
    if (host.nmi()) {
      if (!host.still()) s.waits = false, interrupt(0xFFFA);
    } else if (host.irq()) {
      s.waits = false;
      // (CLI, SEI: what waits gets in after both.)
      if ((!(s.p & 4) || shut) && !host.still() && !s.soon) interrupt(0xFFFE);
    }
    s.soon = false, shut = false;
    if (s.pc == M::kRest || s.waits) {
      s.clock = std::max(s.clock + 1, std::min(until, s.event));
      continue;
    }
#ifdef MOSTRACE
    static struct { uint16_t pc; uint8_t op[3], a, x, y, sp, p; uint64_t clock; } ring[8192]; static unsigned at = 0;
    ring[at++ & 8191] = {s.pc, {host.get(s.pc), host.get(uint16_t(s.pc + 1)), host.get(uint16_t(s.pc + 2))}, s.a, s.x, s.y, s.sp, s.p, s.clock};
    auto told = [&] { for (unsigned i = 0; i < 8192; ++i) { const auto& r = ring[(at + i) & 8191]; std::printf("R %04X %02X %02X %02X %02X %02X %02X %02X %02X %llu\n", r.pc, r.op[0], r.op[1], r.op[2], r.a, r.x, r.y, r.sp, r.p, (unsigned long long)r.clock); } };
    if (host.nowhere(s.pc)) told();
#endif
    if (host.nowhere(s.pc)) { s.lost = true; break; }
    const uint8_t op = fetch();
    const int cycles = kClocks[op];
    if constexpr (M::kExact) {
      // (What it reads or writes, it does in its last clock.)
      s.clock += uint64_t(cycles - 1), crossed = false;
    }
    if constexpr (cmos) {
      // What the later processor has where the first one did nonsense.
      bool done = true;
      const int low = op & 15, high = op >> 4;
      if (low == 7) {
        const uint16_t a = fetch();
        const uint8_t v = rd(a), bit = uint8_t(1 << (high & 7));
        wr(a, high & 8 ? v | bit : v & ~bit);
      } else if (low == 15) {
        const uint8_t v = rd(fetch());
        branch(((v >> (high & 7)) & 1) == (high >> 3));
      } else {
        switch (op) {
          case 0x80: branch(true); break;
          case 0x12: s.a = nz(s.a | rd(pair(fetch()))); break;
          case 0x32: s.a = nz(s.a & rd(pair(fetch()))); break;
          case 0x52: s.a = nz(s.a ^ rd(pair(fetch()))); break;
          case 0x72: add(rd(pair(fetch()))); break;
          case 0x92: wr(pair(fetch()), s.a); break;
          case 0xB2: s.a = nz(rd(pair(fetch()))); break;
          case 0xD2: compare(s.a, rd(pair(fetch()))); break;
          case 0xF2: subtract(rd(pair(fetch()))); break;
          case 0x04: case 0x0C: { const uint16_t a = where(op == 4 ? 1 : 3); const uint8_t v = rd(a); s.p = uint8_t((s.p & ~2) | (v & s.a ? 0 : 2)), wr(a, v | s.a); break; }
          case 0x14: case 0x1C: { const uint16_t a = where(op == 0x14 ? 1 : 3); const uint8_t v = rd(a); s.p = uint8_t((s.p & ~2) | (v & s.a ? 0 : 2)), wr(a, v & ~s.a); break; }
          case 0x64: case 0x74: case 0x9C: wr(where(op == 0x9C ? 3 : (op >> 2) & 7), 0); break;
          case 0x9E: wr(where(7), 0); break;
          case 0x1A: nz(++s.a); break;
          case 0x3A: nz(--s.a); break;
          case 0x5A: push(s.y); break;
          case 0xDA: push(s.x); break;
          case 0x7A: s.y = nz(pop()); break;
          case 0xFA: s.x = nz(pop()); break;
          case 0x89: s.p = uint8_t((s.p & ~2) | (fetch() & s.a ? 0 : 2)); break;
          case 0x34: case 0x3C: test(rd(where((op >> 2) & 7))); break;
          case 0x7C: { const uint16_t a = uint16_t(word() + s.x); const uint8_t l = rd(a); s.pc = uint16_t(l | rd(uint16_t(a + 1)) << 8), tell(2); break; }
          case 0xCB: s.waits = true; break;
          case 0xDB: s.waits = true; break;
          case 0x02: case 0x22: case 0x42: case 0x62: case 0x82: case 0xC2: case 0xE2: case 0x44: case 0x54: case 0xD4: case 0xF4: ++s.pc; break;
          case 0x5C: case 0xDC: case 0xFC: s.pc = uint16_t(s.pc + 2); break;
          default: done = (op & 3) == 3;  // (nothing, one byte long)
        }
      }
      if (done) { s.clock += uint64_t(cycles); continue; }
    }
    switch (op) {
      case 0x00:
        // (It ran into empty space?)
        if (!host.get(s.pc) && !host.get(uint16_t(s.pc + 1)) && ++s.blanks > 2000) { s.lost = true; break; }
        ++s.pc;
        push(uint8_t(s.pc >> 8)), push(uint8_t(s.pc)), push(s.p | 0x30);
        s.p |= 4, s.pc = uint16_t(host.get(0xFFFE) | host.get(0xFFFF) << 8);
        tell(0);
        break;
      case 0x20: {
        const uint16_t a = word(), back = uint16_t(s.pc - 1);
        push(uint8_t(back >> 8)), push(uint8_t(back)), s.pc = a;
        tell(0);
        break;
      }
      case 0x60: {
        const uint8_t low = pop();
        s.pc = uint16_t((low | pop() << 8) + 1);
        if (watch) {
          watch->left(stack());
          // (A jump through a table: the address was put there by hand.)
          if (s.pc != M::kRest && host.get(uint16_t(s.pc - 3)) != 0x20) tell(2);
        }
        break;
      }
      case 0x40: {
        s.p = uint8_t((pop() & ~0x10) | 0x20);
        const uint8_t low = pop();
        s.pc = uint16_t(low | pop() << 8);
        if (watch) watch->left(stack());
        break;
      }
      case 0x4C: {
        const uint16_t from = uint16_t(s.pc - 1);
        s.pc = word();
        // (A program that waits for an interrupt in a circle of its own: straight on to it.)
        if (s.pc == from && !host.irq()) s.clock = std::max(s.clock, std::min(until, s.event));
        else tell(2);
        break;
      }
      case 0x6C: {
        const uint16_t a = word();
        const uint8_t low = rd(a);
        s.pc = uint16_t(low | rd(cmos ? uint16_t(a + 1) : uint16_t((a & 0xFF00) | uint8_t(a + 1))) << 8);
        tell(2);
        break;
      }
      case 0x10: case 0x30: case 0x50: case 0x70: case 0x90: case 0xB0: case 0xD0: case 0xF0: {
        static const uint8_t flag[] = {0x80, 0x40, 1, 2};
        branch(((s.p & flag[op >> 6]) != 0) == (((op >> 5) & 1) != 0));
        break;
      }
      case 0x08: push(s.p | 0x30); break;
      case 0x28: s.soon = s.p & 4, s.p = uint8_t((pop() & ~0x10) | 0x20); break;
      case 0x48: push(s.a); break;
      case 0x68: s.a = nz(pop()); break;
      case 0x18: s.p &= uint8_t(~1); break;
      case 0x38: s.p |= 1; break;
      case 0x58: s.soon = s.p & 4, s.p &= uint8_t(~4); break;
      case 0x78: shut = M::kShuts && !(s.p & 4) && host.irq(), s.p |= 4; break;
      case 0xB8: s.p &= uint8_t(~0x40); break;
      case 0xD8: s.p &= uint8_t(~8); break;
      case 0xF8: s.p |= 8; break;
      case 0x88: nz(--s.y); break;
      case 0xC8: nz(++s.y); break;
      case 0xCA: nz(--s.x); break;
      case 0xE8: nz(++s.x); break;
      case 0x8A: s.a = nz(s.x); break;
      case 0x98: s.a = nz(s.y); break;
      case 0xA8: s.y = nz(s.a); break;
      case 0xAA: s.x = nz(s.a); break;
      case 0xBA: s.x = nz(s.sp); break;
      case 0x9A: s.sp = s.x; break;
      case 0x24: case 0x2C: test(rd(where(op == 0x24 ? 1 : 3))); break;
      case 0x84: case 0x8C: case 0x94: wr(where((op >> 2) & 7), s.y); break;
      case 0x86: case 0x8E: wr(where((op >> 2) & 7), s.x); break;
      case 0x96: wr(uint8_t(fetch() + s.y), s.x); break;
      case 0xA0: s.y = nz(fetch()); break;
      case 0xA2: s.x = nz(fetch()); break;
      case 0xA4: case 0xAC: case 0xB4: case 0xBC: s.y = nz(rd(where((op >> 2) & 7))); break;
      case 0xA6: case 0xAE: s.x = nz(rd(where((op >> 2) & 7))); break;
      case 0xB6: s.x = nz(rd(uint8_t(fetch() + s.y))); break;
      case 0xBE: s.x = nz(rd(uint16_t(word() + s.y))); break;
      case 0xC0: compare(s.y, fetch()); break;
      case 0xC4: case 0xCC: compare(s.y, rd(where((op >> 2) & 7))); break;
      case 0xE0: compare(s.x, fetch()); break;
      case 0xE4: case 0xEC: compare(s.x, rd(where((op >> 2) & 7))); break;
      case 0x0A: carry(s.a & 0x80), s.a = nz(uint8_t(s.a << 1)); break;
      case 0x4A: carry(s.a & 1), s.a = nz(uint8_t(s.a >> 1)); break;
      case 0x2A: { const uint8_t v = uint8_t(s.a << 1 | (s.p & 1)); carry(s.a & 0x80), s.a = nz(v); break; }
      case 0x6A: { const uint8_t v = uint8_t(s.a >> 1 | (s.p & 1) << 7); carry(s.a & 1), s.a = nz(v); break; }
      // Nothing, in many lengths.
      case 0x1A: case 0x3A: case 0x5A: case 0x7A: case 0xDA: case 0xEA: case 0xFA: break;
      case 0x80: case 0x82: case 0x89: case 0xC2: case 0xE2: case 0x04: case 0x44: case 0x64: case 0x14: case 0x34: case 0x54: case 0x74: case 0xD4: case 0xF4: ++s.pc; break;
      case 0x0C: case 0x1C: case 0x3C: case 0x5C: case 0x7C: case 0xDC: case 0xFC: s.pc = uint16_t(s.pc + 2); break;
      // What nobody meant it to do, and packers use all the same.
      case 0x0B: case 0x2B: s.a = nz(s.a & fetch()), carry(s.a & 0x80); break;
      case 0x4B: { const uint8_t v = s.a & fetch(); carry(v & 1), s.a = nz(uint8_t(v >> 1)); break; }
      case 0x6B: { const uint8_t v = s.a & fetch(); s.a = nz(uint8_t(v >> 1 | (s.p & 1) << 7)); carry(s.a & 0x40), s.p = uint8_t((s.p & ~0x40) | (((s.a << 1) ^ s.a) & 0x40)); break; }
      case 0xCB: { const uint8_t v = fetch(), t = s.a & s.x; carry(t >= v), s.x = nz(uint8_t(t - v)); break; }
      case 0xAB: s.a = s.x = nz(fetch()); break;
      case 0xBB: s.a = s.x = s.sp = nz(rd(where(6)) & s.sp); break;
      case 0x8B: s.a = nz(s.x & fetch()); break;
      case 0x9C: { const uint16_t a = where(7); wr(a, uint8_t(s.y & ((a >> 8) + 1))); break; }
      case 0x9E: { const uint16_t a = where(6); wr(a, uint8_t(s.x & ((a >> 8) + 1))); break; }
      case 0x9F: { const uint16_t a = where(6); wr(a, uint8_t(s.a & s.x & ((a >> 8) + 1))); break; }
      case 0x9B: { const uint16_t a = where(6); s.sp = s.a & s.x, wr(a, uint8_t(s.sp & ((a >> 8) + 1))); break; }
      case 0x93: { const uint16_t a = where(4); wr(a, uint8_t(s.a & s.x & ((a >> 8) + 1))); break; }
      case 0x02: case 0x12: case 0x22: case 0x32: case 0x42: case 0x52: case 0x62: case 0x72: case 0x92: case 0xB2: case 0xD2: case 0xF2:
#ifdef MOSTRACE
        told();
#endif
        s.lost = true; break;
      default: {
        const int mode = (op >> 2) & 7, what = op >> 5;
        if ((op & 3) == 1) {
          if (what == 4) { wr(where(mode), s.a); break; }
          const uint8_t v = rd(where(mode));
          switch (what) {
            case 0: s.a = nz(s.a | v); break;
            case 1: s.a = nz(s.a & v); break;
            case 2: s.a = nz(s.a ^ v); break;
            case 3: add(v); break;
            case 5: s.a = nz(v); break;
            case 6: compare(s.a, v); break;
            default: subtract(v);
          }
          break;
        }
        // Read, change, write; with 3 at the end both halves at once, as nobody meant it.
        const bool both = (op & 3) == 3;
        if (what == 4) { wr(mode == 5 ? uint8_t(fetch() + s.y) : where(mode), s.a & s.x); break; }
        if (what == 5) { s.a = s.x = nz(rd(mode == 5 ? uint8_t(fetch() + s.y) : mode == 7 ? uint16_t(word() + s.y) : where(mode))); break; }
        if (both && mode == 2) { subtract(fetch()); break; }
        const uint16_t a = where(mode);
        uint8_t v = rd(a);
        if constexpr (M::kExact) s.clock -= 1, host.put(a, v), s.clock += 1;  // (it writes back what it read before it writes the new value)
        switch (what) {
          case 0: carry(v & 0x80), v = uint8_t(v << 1); break;
          case 1: { const uint8_t r = uint8_t(v << 1 | (s.p & 1)); carry(v & 0x80), v = r; break; }
          case 2: carry(v & 1), v = uint8_t(v >> 1); break;
          case 3: { const uint8_t r = uint8_t(v >> 1 | (s.p & 1) << 7); carry(v & 1), v = r; break; }
          case 6: --v; break;
          default: ++v;
        }
        wr(a, v);
        if (!both) nz(v);
        else if (what == 0) s.a = nz(s.a | v);
        else if (what == 1) s.a = nz(s.a & v);
        else if (what == 2) s.a = nz(s.a ^ v);
        else if (what == 3) add(v);
        else if (what == 6) compare(s.a, v);
        else subtract(v);
      }
    }
    if constexpr (M::kExact) s.clock += crossed && cycles == ((op & 0x1C) == 0x10 ? 5 : 4) ? 2 : 1;
    else s.clock += uint64_t(cycles);
  }
}

} // namespace m6502
} // namespace gamemusic
