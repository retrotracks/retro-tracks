// A Motorola 68000 with the finer points programs for home computers rely on: it has fetched the next two words before it does
// an instruction, traces, stumbles over odd addresses and over places where nothing answers. (The Mega Drive has a simpler one
// of its own, genesis.cpp; its instructions are these.) The machine, `Own`, has: read8, read16, write8, write16 (fault() when
// nothing is there), looked/wrote for the watch, reset(), functionAt(), stacked() (a byte of the stack).
#pragma once

#include <algorithm>
#include <bit>
#include <cstdint>
#include <utility>

#include "watch.h"

namespace gamemusic {
namespace {

constexpr uint16_t fC = 1, fV = 2, fZ = 4, fN = 8, fX = 16, fS = 0x2000;
constexpr uint32_t maskOf(int sz) { return sz == 0 ? 0xFFu : sz == 1 ? 0xFFFFu : 0xFFFFFFFFu; }
constexpr uint32_t msbOf(int sz) { return sz == 0 ? 0x80u : sz == 1 ? 0x8000u : 0x80000000u; }

struct M68Core {
  uint32_t d[8], a[8], pc, other;  // other: the stack pointer not in use
  uint16_t sr, ir, irc, now;       // ir: the word at pc; irc: the one behind it; now: the present instruction
  bool stopped, lost;
  uint64_t clock;
};

template <class Own, class State> class M68000 : public ChipMachine {
public:
  static constexpr uint32_t kRest = 0xFFFFFE;  // where the program rests between two calls by hand
  State s;

protected:
  bool taken_ = false, last_ = false;  // the next word is read already; a MOVE is writing
  Watch* see_ = nullptr;
  uint64_t cyc = 0;    // the present instruction's clocks
  uint32_t opAt_ = 0;  // where it began
  int bad_ = 0;        // something went wrong in it: the vector
  uint32_t badAt_ = 0;
  bool badReads_ = false, away_ = false, off_ = false;  // away_: the program went somewhere else; off_: there is no such instruction

  Own& own() { return static_cast<Own&>(*this); }

  // --- The bus ---
  uint16_t word(uint32_t a) {
    cyc += 4;
    return a & 1 ? fault(3, a, true), uint16_t(0) : own().read16(a & 0xFFFFFF);
  }
  uint8_t rb(uint32_t a, bool stack = false) {
    cyc += 4;
    if (see_ && !stack) own().looked(a & 0xFFFFFF, 1);
    return own().read8(a & 0xFFFFFF);
  }
  uint16_t rw(uint32_t a, bool stack = false) {
    if (see_ && !stack) own().looked(a & 0xFFFFFF, 2);
    return word(a);
  }
  uint32_t rl(uint32_t a, bool stack = false) {
    const uint32_t h = rw(a, stack);
    return h << 16 | rw(a + 2, stack);
  }
  void wb(uint32_t a, uint8_t v, bool stack = false) {
    cyc += 4;
    if (bad_) return;
    if (see_ && !stack) own().wrote(a & 0xFFFFFF, v, 1);
    own().write8(a & 0xFFFFFF, v);
  }
  void ww(uint32_t a, uint16_t v, bool stack = false) {
    cyc += 4;
    if (a & 1) fault(3, a, false);
    if (bad_) return;
    if (see_ && !stack) own().wrote(a & 0xFFFFFF, v, 2);
    own().write16(a & 0xFFFFFF, v);
  }
  void wl(uint32_t a, uint32_t v, bool stack = false) { ww(a, uint16_t(v >> 16), stack), ww(a + 2, uint16_t(v), stack); }
  uint16_t fetch() {
    const uint16_t v = s.irc;
    s.pc += 2, s.irc = word(s.pc);
    return v;
  }
  uint32_t fetch32() {
    const uint32_t h = fetch();
    return h << 16 | fetch();
  }
  void jump(uint32_t to) {
    // (To an odd address: what is put down then is the place of the last word it had fetched.)
    const uint32_t was = std::max(opAt_ + 2, s.pc - 2);
    s.pc = to & 0xFFFFFF, away_ = true;
    if (s.pc == kRest) return;
    s.ir = word(s.pc);
    if (bad_ && (to & 1)) s.pc = was;
    if (!bad_) s.irc = word(s.pc + 2);
  }
  void push16(uint16_t v) { s.a[7] -= 2, ww(s.a[7], v, true); }
  void push32(uint32_t v) { s.a[7] -= 4, wl(s.a[7], v, true); }
  uint16_t pop16() {
    const uint16_t v = rw(s.a[7], true);
    s.a[7] += 2;
    return v;
  }
  uint32_t pop32() {
    const uint32_t v = rl(s.a[7], true);
    s.a[7] += 4;
    return v;
  }

  // --- For the watch ---
  uint64_t highs() const {
    uint64_t v = uint64_t(1) << 56;
    for (int i = 0; i < 7; ++i) v |= uint64_t(uint8_t(s.d[i] >> 8)) << (8 * i);
    return v;
  }
  void told(uint8_t* r, bool interrupt) {
    for (int i = 0; i < 8; ++i) r[i] = uint8_t(s.d[i]);
    see_->now = s.clock;
    for (int i = 0; i < kRegisters; ++i) see_->given[i] = interrupt ? uint8_t(0) : own().stacked(4 + i);
  }
  void entered(bool interrupt) {
    if (!see_) return;
    uint8_t r[kRegisters];
    told(r, interrupt), see_->enter(own().functionAt(s.pc), s.a[7], interrupt, r, highs());
  }
  void jumped() {
    if (!see_) return;
    uint8_t r[kRegisters];
    told(r, false), see_->jump(own().functionAt(s.pc), s.a[7], r, highs());
  }
  void returned() {
    if (see_) see_->now = s.clock, see_->left(s.a[7]);
  }
  void setA(int n, uint32_t v) {
    if (n == 7 && see_ && v != s.a[7]) see_->switched(s.a[7], v);
    s.a[n] = v;
  }
  void setSR(uint16_t v) {
    v &= 0xA71F;
    if ((v ^ s.sr) & fS) std::swap(s.a[7], s.other);
    s.sr = v;
  }
  bool test(int cc) const {
    const bool c = s.sr & fC, v = s.sr & fV, z = s.sr & fZ, n = s.sr & fN;
    switch (cc) {
      case 0: return true;
      case 1: return false;
      case 2: return !c && !z;
      case 3: return c || z;
      case 4: return !c;
      case 5: return c;
      case 6: return !z;
      case 7: return z;
      case 8: return !v;
      case 9: return v;
      case 10: return !n;
      case 11: return n;
      case 12: return n == v;
      case 13: return n != v;
      case 14: return !z && n == v;
      default: return z || n != v;
    }
  }
  void logic(uint32_t v, int sz) {
    v &= maskOf(sz);
    s.sr = uint16_t((s.sr & ~(fN | fZ | fV | fC)) | (v & msbOf(sz) ? fN : 0) | (v ? 0 : fZ));
  }
  // dst + src (+ X); `x`: ADDX, which keeps Z when the result is 0.
  uint32_t add(uint32_t src, uint32_t dst, int sz, bool x = false) {
    const uint32_t m = maskOf(sz), n = msbOf(sz);
    src &= m, dst &= m;
    const uint64_t wide = uint64_t(src) + dst + (x && (s.sr & fX) ? 1 : 0);
    const uint32_t r = uint32_t(wide) & m;
    uint16_t f = uint16_t(s.sr & ~(fX | fN | fZ | fV | fC));
    if (wide > m) f |= fC | fX;
    if (~(src ^ dst) & (r ^ dst) & n) f |= fV;
    if (r & n) f |= fN;
    if (x) f |= r ? 0 : (s.sr & fZ);
    else if (!r) f |= fZ;
    s.sr = f;
    return r;
  }
  // dst - src (- X); kind 0 SUB, 1 CMP (X left alone), 2 SUBX (Z kept when the result is 0).
  uint32_t sub(uint32_t src, uint32_t dst, int sz, int kind = 0) {
    const uint32_t m = maskOf(sz), n = msbOf(sz);
    src &= m, dst &= m;
    const uint64_t take = uint64_t(src) + (kind == 2 && (s.sr & fX) ? 1 : 0);
    const uint32_t r = uint32_t(uint64_t(dst) - take) & m;
    uint16_t f = uint16_t(s.sr & ~(fN | fZ | fV | fC | (kind == 1 ? 0 : fX)));
    if (take > dst) f |= kind == 1 ? fC : fC | fX;
    if ((src ^ dst) & (r ^ dst) & n) f |= fV;
    if (r & n) f |= fN;
    if (kind == 2) f |= r ? 0 : (s.sr & fZ);
    else if (!r) f |= fZ;
    s.sr = f;
    return r;
  }
  uint8_t bcdAdd(uint8_t src, uint8_t dst) {
    uint32_t r = (src & 15u) + (dst & 15u) + (s.sr & fX ? 1u : 0u);
    if (r > 9) r += 6;
    r += (src & 0xF0u) + (dst & 0xF0u);
    const bool c = r > 0x99;
    if (c) r -= 0xA0;
    s.sr = uint16_t((s.sr & ~(fX | fC | fN)) | (c ? fX | fC : 0) | (r & 0x80 ? fN : 0));
    if (r & 0xFF) s.sr &= ~fZ;
    return uint8_t(r);
  }
  uint8_t bcdSub(uint8_t src, uint8_t dst) {
    uint32_t r = (dst & 15u) - (src & 15u) - (s.sr & fX ? 1u : 0u);
    if (r > 9) r -= 6;
    r += (dst & 0xF0u) - (src & 0xF0u);
    const bool c = r > 0x99;
    if (c) r += 0xA0;
    s.sr = uint16_t((s.sr & ~(fX | fC | fN)) | (c ? fX | fC : 0) | (r & 0x80 ? fN : 0));
    if (r & 0xFF) s.sr &= ~fZ;
    return uint8_t(r);
  }

  // An operand: a data register, an address register, a place in memory, or a value.
  struct Ea {
    int kind;   // 0 Dn, 1 An, 2 memory, 3 a value
    uint32_t at;
    bool stack;
  };
  uint32_t indexed(uint32_t base) {
    const uint16_t ext = fetch();
    const int r = (ext >> 12) & 7;
    uint32_t x = ext & 0x8000 ? s.a[r] : s.d[r];
    if (!(ext & 0x800)) x = uint32_t(int32_t(int16_t(x)));
    cyc += 2;
    return base + uint32_t(int32_t(int8_t(ext))) + x;
  }
  Ea ea(int mode, int reg, int sz) {
    const uint32_t step = sz == 0 ? (reg == 7 ? 2u : 1u) : sz == 1 ? 2u : 4u;
    switch (mode) {
      case 0: return {0, uint32_t(reg), false};
      case 1: return {1, uint32_t(reg), false};
      case 2: return {2, s.a[reg], reg == 7};
      case 3: {
        const uint32_t at = s.a[reg];
        s.a[reg] += step;
        return {2, at, reg == 7};
      }
      case 4:
        s.a[reg] -= step, cyc += 2;
        return {2, s.a[reg], reg == 7};
      case 5: {
        const uint32_t base = s.a[reg];
        return {2, base + uint32_t(int32_t(int16_t(fetch()))), reg == 7};
      }
      case 6: return {2, indexed(s.a[reg]), reg == 7};
      default:
        switch (reg) {
          case 0: return {2, uint32_t(int32_t(int16_t(fetch()))), false};
          case 1: return {2, fetch32(), false};
          case 2: {
            const uint32_t base = s.pc;
            return {2, base + uint32_t(int32_t(int16_t(fetch()))), false};
          }
          case 3: {
            const uint32_t base = s.pc;
            return {2, indexed(base), false};
          }
          case 4: {
            if (sz == 2) return {3, fetch32(), false};
            const uint16_t v = fetch();
            return {3, sz == 0 ? v & 0xFFu : v, false};
          }
          default:
            illegal();
            return {3, 0, false};
        }
    }
  }
  uint32_t get(const Ea& e, int sz) {
    switch (e.kind) {
      case 0: return s.d[e.at] & maskOf(sz);
      case 1: return s.a[e.at] & maskOf(sz);
      case 2: return sz == 0 ? rb(e.at, e.stack) : sz == 1 ? rw(e.at, e.stack) : rl(e.at, e.stack);
      default: return e.at & maskOf(sz);
    }
  }
  // An instruction that reads a place, changes it and puts it back takes the next word of the program before it writes; a MOVE
  // writes first (but to -(An)). Programs that change the instruction right behind the one that runs live on this difference.
  void ahead() {
    if (!taken_) taken_ = true, s.ir = s.irc, s.irc = word(s.pc + 2);
  }
  void set(const Ea& e, int sz, uint32_t v) {
    switch (e.kind) {
      case 0: s.d[e.at] = (s.d[e.at] & ~maskOf(sz)) | (v & maskOf(sz)); break;
      case 1: setA(int(e.at), sz == 1 ? uint32_t(int32_t(int16_t(v))) : v); break;
      case 2:
        if (!last_) ahead();
        if (sz == 0) wb(e.at, uint8_t(v), e.stack);
        else if (sz == 1) ww(e.at, uint16_t(v), e.stack);
        else wl(e.at, v, e.stack);
        break;
      default: break;
    }
  }
  uint32_t immediate(int sz) { return sz == 2 ? fetch32() : sz == 1 ? fetch() : fetch() & 0xFFu; }

  // An exception: the vector's program; `back` is where it goes on.
  void excepted(int, uint32_t) {}  // (for a study: what went wrong where)
  void exception(int vector, uint32_t back) {
    if (vector < 24) own().excepted(vector, back);
    const uint16_t old = s.sr;
    setSR(uint16_t((s.sr | fS) & ~0x8000));
    push32(back), push16(old);
    cyc += 10;
    jump(rl(uint32_t(vector) * 4, true));
  }
  void illegal() {
    if (!off_) exception((s.now >> 12) == 10 ? 10 : (s.now >> 12) == 15 ? 11 : 4, opAt_), off_ = true;
  }
  bool privileged() {
    if (s.sr & fS) return true;
    exception(8, opAt_), off_ = true;  // (no trace after it: it was not carried out)
    return false;
  }
  // An odd address, or one where nothing answers.
  void fault(int vector, uint32_t a, bool reads) {
    if (!bad_) bad_ = vector, badAt_ = a, badReads_ = reads;
  }
  void failed() {
    const int vector = bad_;
    const uint32_t at = badAt_;
    const uint16_t old = s.sr, what = uint16_t((badReads_ ? 0x10 : 0) | (old & fS ? 5 : 1));
    bad_ = 0, off_ = true;  // (no trace after it either: it was broken off)
    own().excepted(vector, at);
    setSR(uint16_t((s.sr | fS) & ~0x8000));
    push32(s.pc), push16(old), push16(s.now), push32(at), push16(what);
    cyc += 22;
    const uint32_t to = rl(uint32_t(vector) * 4, true);
    if (bad_ || (to & 1)) s.lost = true;  // (a second one: the processor stops for good)
    else jump(to);
  }
  void interrupted(int level, int vector) {
    s.stopped = false;
    const uint16_t old = s.sr;
    cyc = 0;
    setSR(uint16_t(((s.sr | fS) & ~0x8700) | level << 8));
    push32(s.pc), push16(old);
    cyc += 24;
    jump(rl(uint32_t(vector) * 4, true));
    s.clock += (cyc + 3) & ~uint64_t(3);
    if (bad_) s.lost = true;
    entered(true);
  }

  void step() {
    cyc = 0, off_ = away_ = taken_ = false;
    opAt_ = s.pc;
    const bool traced = s.sr & 0x8000;
    const uint16_t op = s.now = s.ir;
    s.pc += 2;
    switch (op >> 12) {
      case 0x0: line0(op); break;
      case 0x1: move(op, 0); break;
      case 0x2: move(op, 2); break;
      case 0x3: move(op, 1); break;
      case 0x4: line4(op); break;
      case 0x5: line5(op); break;
      case 0x6: branch(op); break;
      case 0x7:
        if (op & 0x100) illegal();
        else s.d[(op >> 9) & 7] = uint32_t(int32_t(int8_t(op))), logic(s.d[(op >> 9) & 7], 2);
        break;
      case 0x8: line8(op); break;
      case 0x9: addSub(op, true); break;
      case 0xB: lineB(op); break;
      case 0xC: lineC(op); break;
      case 0xD: addSub(op, false); break;
      case 0xE: shift(op); break;
      default: illegal(); break;
    }
    if (bad_) failed();
    else if (!away_) ahead();
    if (bad_) failed();
    if (traced && !off_ && !s.lost) exception(9, s.pc);
    if (bad_) s.lost = true;
    s.clock += (cyc + 3) & ~uint64_t(3);  // (the machine's memory is there for the processor every fourth clock)
  }

  void bitOp(int type, uint32_t number, int mode, int reg) {
    if (mode == 0) {
      const uint32_t bit = 1u << (number & 31), v = s.d[reg];
      s.sr = uint16_t((s.sr & ~fZ) | (v & bit ? 0 : fZ));
      if (type == 1) s.d[reg] = v ^ bit, cyc += 2;
      else if (type == 2) s.d[reg] = v & ~bit, cyc += 4;
      else if (type == 3) s.d[reg] = v | bit, cyc += 2;
      cyc += 2;
      return;
    }
    const uint32_t bit = 1u << (number & 7);
    const Ea e = ea(mode, reg, 0);
    const uint32_t v = get(e, 0);
    s.sr = uint16_t((s.sr & ~fZ) | (v & bit ? 0 : fZ));
    if (type == 1) set(e, 0, v ^ bit);
    else if (type == 2) set(e, 0, v & ~bit);
    else if (type == 3) set(e, 0, v | bit);
  }
  void line0(uint16_t op) {
    const int mode = (op >> 3) & 7, reg = op & 7, sz = (op >> 6) & 3;
    if (op & 0x100) {
      if (mode == 1) {
        // MOVEP: every other byte.
        const int dn = (op >> 9) & 7, opm = (op >> 6) & 7;
        const uint32_t at = s.a[reg] + uint32_t(int32_t(int16_t(fetch())));
        switch (opm) {
          case 4: s.d[dn] = (s.d[dn] & 0xFFFF0000u) | uint32_t(rb(at)) << 8 | rb(at + 2); break;
          case 5: s.d[dn] = uint32_t(rb(at)) << 24 | uint32_t(rb(at + 2)) << 16 | uint32_t(rb(at + 4)) << 8 | rb(at + 6); break;
          case 6: wb(at, uint8_t(s.d[dn] >> 8)), wb(at + 2, uint8_t(s.d[dn])); break;
          default: wb(at, uint8_t(s.d[dn] >> 24)), wb(at + 2, uint8_t(s.d[dn] >> 16)), wb(at + 4, uint8_t(s.d[dn] >> 8)), wb(at + 6, uint8_t(s.d[dn])); break;
        }
        return;
      }
      bitOp(sz, s.d[(op >> 9) & 7], mode, reg);
      return;
    }
    const int kind = (op >> 9) & 7;
    if (kind == 4) {
      const uint32_t number = fetch() & 0xFF;
      bitOp(sz, number, mode, reg);
      return;
    }
    if (kind == 0 || kind == 1 || kind == 5) {
      auto apply = [&](uint32_t a, uint32_t b) { return kind == 0 ? a | b : kind == 1 ? a & b : a ^ b; };
      if ((op & 0xFF) == 0x3C) {  // to CCR
        const uint32_t v = fetch() & 0x1F;
        s.sr = uint16_t((s.sr & 0xFF00) | (apply(s.sr & 0x1F, v) & 0x1F));
        cyc += 12;
        return;
      }
      if ((op & 0xFF) == 0x7C) {  // to SR
        const uint16_t v = fetch();
        if (privileged()) setSR(uint16_t(apply(s.sr, v))), cyc += 12;
        return;
      }
      if (sz == 3) {
        illegal();
        return;
      }
      const uint32_t imm = immediate(sz);
      const Ea e = ea(mode, reg, sz);
      const uint32_t v = apply(get(e, sz), imm);
      if (sz == 2 && !mode) cyc += 4;
      set(e, sz, v), logic(v, sz);
      return;
    }
    if (kind == 2 || kind == 3 || kind == 6) {
      if (sz == 3) {
        illegal();
        return;
      }
      const uint32_t imm = immediate(sz);
      const Ea e = ea(mode, reg, sz);
      const uint32_t v = get(e, sz);
      if (sz == 2 && !mode) cyc += kind == 6 ? 2 : 4;
      if (kind == 2) set(e, sz, sub(imm, v, sz));
      else if (kind == 3) set(e, sz, add(imm, v, sz));
      else sub(imm, v, sz, 1);
      return;
    }
    illegal();
  }
  void move(uint16_t op, int sz) {
    const int dm = (op >> 6) & 7, dr = (op >> 9) & 7;
    const Ea src = ea((op >> 3) & 7, op & 7, sz);
    const uint32_t v = get(src, sz);
    if (dm == 1) {
      setA(dr, sz == 1 ? uint32_t(int32_t(int16_t(v))) : v);
      return;
    }
    const Ea dst = ea(dm, dr, sz);
    last_ = dm != 4;
    set(dst, sz, v), logic(v, sz);
    last_ = false;
  }
  void movem(uint16_t op, bool toMemory) {
    const int mode = (op >> 3) & 7, reg = op & 7, sz = op & 0x40 ? 2 : 1;
    const uint32_t step = sz == 2 ? 4 : 2;
    const uint16_t mask = fetch();
    const bool stack = reg == 7 && mode >= 2 && mode <= 6;
    if (toMemory) {
      if (mode == 4) {
        uint32_t at = s.a[reg];
        const uint32_t before[16] = {s.d[0], s.d[1], s.d[2], s.d[3], s.d[4], s.d[5], s.d[6], s.d[7], s.a[0], s.a[1], s.a[2], s.a[3], s.a[4], s.a[5], s.a[6], s.a[7]};
        for (int i = 0; i < 16; ++i) {
          if (!(mask >> i & 1)) continue;
          at -= step;
          const uint32_t v = before[15 - i];
          if (sz == 2) wl(at, v, stack);
          else ww(at, uint16_t(v), stack);
        }
        s.a[reg] = at;
        return;
      }
      uint32_t at = ea(mode, reg, sz).at;
      for (int i = 0; i < 16; ++i) {
        if (!(mask >> i & 1)) continue;
        const uint32_t v = i < 8 ? s.d[i] : s.a[i - 8];
        if (sz == 2) wl(at, v, stack);
        else ww(at, uint16_t(v), stack);
        at += step;
      }
      // (What it notes down when this fails is a word further on: Blood Money lays out its next part by that.)
      if (bad_) s.pc += 2;
      return;
    }
    uint32_t at = mode == 3 ? s.a[reg] : ea(mode, reg, sz).at;
    cyc += 4;
    for (int i = 0; i < 16; ++i) {
      if (!(mask >> i & 1)) continue;
      const uint32_t v = sz == 2 ? rl(at, stack) : uint32_t(int32_t(int16_t(rw(at, stack))));
      if (i < 8) s.d[i] = v;
      else if (mode != 3 || i - 8 != reg) setA(i - 8, v);  // (the one it goes along with gets its own value below)
      at += step;
    }
    if (mode == 3) s.a[reg] = at;
  }
  void line4(uint16_t op) {
    const int mode = (op >> 3) & 7, reg = op & 7, sz = (op >> 6) & 3;
    if (op & 0x100) {
      if ((op & 0x1C0) == 0x1C0) {  // LEA
        const Ea e = ea(mode, reg, 2);
        setA((op >> 9) & 7, e.at);
        return;
      }
      if ((op & 0x1C0) == 0x180) {  // CHK
        const Ea e = ea(mode, reg, 1);
        const int32_t bound = int16_t(get(e, 1)), v = int16_t(s.d[(op >> 9) & 7]);
        if (v < 0 || v > bound) {
          s.sr = uint16_t((s.sr & ~fN) | (v < 0 ? fN : 0));
          exception(6, s.pc);
        }
        return;
      }
      illegal();
      return;
    }
    switch ((op >> 8) & 0xF) {
      case 0x0:
        if (sz == 3) {  // MOVE from SR
          set(ea(mode, reg, 1), 1, s.sr);
        } else {  // NEGX
          const Ea e = ea(mode, reg, sz);
          set(e, sz, sub(get(e, sz), 0, sz, 2));
        }
        return;
      case 0x2:
        if (sz == 3) {
          illegal();
        } else {  // CLR
          const Ea e = ea(mode, reg, sz);
          if (e.kind == 2) get(e, sz);  // (it reads the place first)
          else if (sz == 2) cyc += 2;
          set(e, sz, 0), logic(0, sz);
        }
        return;
      case 0x4:
        if (sz == 3) {  // MOVE to CCR
          const uint32_t v = get(ea(mode, reg, 1), 1);
          s.sr = uint16_t((s.sr & 0xFF00) | (v & 0x1F));
          cyc += 8;
        } else {  // NEG
          const Ea e = ea(mode, reg, sz);
          if (sz == 2 && !mode) cyc += 2;
          set(e, sz, sub(get(e, sz), 0, sz));
        }
        return;
      case 0x6:
        if (sz == 3) {  // MOVE to SR
          const uint32_t v = get(ea(mode, reg, 1), 1);
          if (privileged()) setSR(uint16_t(v)), cyc += 8;
        } else {  // NOT
          const Ea e = ea(mode, reg, sz);
          const uint32_t v = ~get(e, sz);
          if (sz == 2 && !mode) cyc += 2;
          set(e, sz, v), logic(v, sz);
        }
        return;
      case 0x8:
        if (sz == 0) {  // NBCD
          const Ea e = ea(mode, reg, 0);
          set(e, 0, bcdSub(uint8_t(get(e, 0)), 0));
        } else if (sz == 1) {
          if (mode == 0) {  // SWAP
            s.d[reg] = s.d[reg] << 16 | s.d[reg] >> 16;
            logic(s.d[reg], 2);
          } else {  // PEA
            const uint32_t at = ea(mode, reg, 2).at;
            push32(at);
          }
        } else if (mode == 0) {  // EXT
          if (sz == 2) s.d[reg] = (s.d[reg] & 0xFFFF0000u) | uint16_t(int16_t(int8_t(s.d[reg]))), logic(s.d[reg], 1);
          else s.d[reg] = uint32_t(int32_t(int16_t(s.d[reg]))), logic(s.d[reg], 2);
        } else {
          movem(op, true);
        }
        return;
      case 0xA:
        if (op == 0x4AFC) {
          illegal();
        } else if (sz == 3) {  // TAS
          const Ea e = ea(mode, reg, 0);
          const uint32_t v = get(e, 0);
          logic(v, 0), set(e, 0, v | 0x80);
        } else {  // TST
          logic(get(ea(mode, reg, sz), sz), sz);
        }
        return;
      case 0xC:
        if (sz >= 2) movem(op, false);
        else illegal();
        return;
      case 0xE:
        if (sz == 1) {
          switch (mode) {
            case 0: case 1: exception(32 + (op & 15), s.pc), entered(false); return;  // TRAP
            case 2: {  // LINK
              const int32_t d = int16_t(fetch());
              push32(s.a[reg]);
              s.a[reg] = s.a[7];
              setA(7, s.a[7] + uint32_t(d));
              return;
            }
            case 3:  // UNLK
              setA(7, s.a[reg]);
              s.a[reg] = pop32();
              return;
            case 4: if (privileged()) s.other = s.a[reg]; return;  // MOVE An, USP
            case 5: if (privileged()) s.a[reg] = s.other; return;  // MOVE USP, An
            case 7: illegal(); return;
            default:
              switch (op & 7) {
                case 0: if (privileged()) cyc += 128, own().reset(); return;  // RESET
                case 1: return;                                // NOP
                case 2: {                                      // STOP
                  const uint16_t v = fetch();
                  if (privileged()) setSR(v), s.stopped = true;
                  return;
                }
                case 3:  // RTE
                  if (privileged()) {
                    const uint16_t v = pop16();
                    const uint32_t to = pop32();
                    setSR(v);
                    jump(to), returned();
                  }
                  return;
                case 5: jump(pop32()), returned(); return;  // RTS
                case 6: if (s.sr & fV) exception(7, s.pc); return;  // TRAPV
                case 7: {  // RTR
                  const uint16_t v = pop16();
                  s.sr = uint16_t((s.sr & 0xFF00) | (v & 0x1F));
                  jump(pop32()), returned();
                  return;
                }
                default: illegal(); return;
              }
          }
        }
        if (sz == 2) {  // JSR
          const uint32_t to = ea(mode, reg, 2).at;
          if (to & 1) { jump(to); return; }  // (it looks there before it puts down the way back: Blood Money counts on it)
          push32(s.pc), cyc -= (op & 0x3F) == 0x39 ? 4 : 0;
          jump(to), entered(false);
          return;
        }
        if (sz == 3) {  // JMP
          const uint32_t to = ea(mode, reg, 2).at;
          cyc -= (op & 0x3F) == 0x39 ? 4 : 0;
          jump(to), jumped();
          return;
        }
        illegal();
        return;
      default:
        illegal();
        return;
    }
  }
  void line5(uint16_t op) {
    const int sz = (op >> 6) & 3, mode = (op >> 3) & 7, reg = op & 7;
    if (sz == 3) {
      const int cc = (op >> 8) & 15;
      if (mode == 1) {  // DBcc
        const uint32_t base = s.pc;
        const int32_t d = int16_t(fetch());
        if (!test(cc)) {
          const uint16_t c = uint16_t(s.d[reg] - 1);
          s.d[reg] = (s.d[reg] & 0xFFFF0000u) | c;
          if (c != 0xFFFF) jump(base + uint32_t(d));
          else cyc += 6;
        } else {
          cyc += 4;
        }
        return;
      }
      const Ea e = ea(mode, reg, 0);  // Scc (it reads the place first)
      if (e.kind == 2) get(e, 0);
      else if (test(cc)) cyc += 2;
      set(e, 0, test(cc) ? 0xFF : 0);
      return;
    }
    uint32_t q = (op >> 9) & 7;
    if (!q) q = 8;
    if (mode == 1) {  // ADDQ / SUBQ to an address register: all of it, no flags
      setA(reg, op & 0x100 ? s.a[reg] - q : s.a[reg] + q);
      cyc += 4;
      return;
    }
    const Ea e = ea(mode, reg, sz);
    const uint32_t v = get(e, sz);
    if (sz == 2 && !mode) cyc += 4;
    set(e, sz, op & 0x100 ? sub(q, v, sz) : add(q, v, sz));
  }
  void branch(uint16_t op) {
    const int cc = (op >> 8) & 15;
    const uint32_t base = s.pc;
    int32_t d = int8_t(op & 0xFF);
    if (!d) d = int16_t(fetch());
    if (cc == 1) {  // BSR
      push32(s.pc);
      jump(base + uint32_t(d)), entered(false);
      return;
    }
    if (test(cc)) jump(base + uint32_t(d)), cyc += op & 0xFF ? 2 : 0;
    else cyc += 4;
  }
  // AND, OR: with a data register, either way.
  void andOr(uint16_t op, bool isAnd) {
    const int dn = (op >> 9) & 7, opm = (op >> 6) & 7, sz = opm & 3;
    const Ea e = ea((op >> 3) & 7, op & 7, sz);
    const uint32_t v = isAnd ? get(e, sz) & s.d[dn] : get(e, sz) | s.d[dn];
    if (sz == 2) cyc += opm < 4 && e.kind == 2 ? 2 : opm < 4 ? 4 : 0;
    if (opm < 4) s.d[dn] = (s.d[dn] & ~maskOf(sz)) | (v & maskOf(sz));
    else set(e, sz, v);
    logic(v, sz);
  }
  void line8(uint16_t op) {
    const int dn = (op >> 9) & 7, opm = (op >> 6) & 7, mode = (op >> 3) & 7, reg = op & 7;
    if (opm == 3 || opm == 7) {
      const uint32_t div = get(ea(mode, reg, 1), 1);
      if (!div) {
        exception(5, s.pc);
        return;
      }
      if (opm == 3) {  // DIVU
        const uint32_t q = s.d[dn] / div, r = s.d[dn] % div;
        cyc += 136;
        if (q > 0xFFFF) {
          s.sr = uint16_t((s.sr & ~fC) | fV | fN);
          return;
        }
        s.d[dn] = r << 16 | q;
      } else {  // DIVS
        const int64_t a = int32_t(s.d[dn]), b = int16_t(div), q = a / b, r = a % b;
        cyc += 156;
        if (q < -32768 || q > 32767) {
          s.sr = uint16_t((s.sr & ~fC) | fV | fN);
          return;
        }
        s.d[dn] = uint32_t(uint16_t(r)) << 16 | uint16_t(q);
      }
      s.sr = uint16_t((s.sr & ~(fN | fZ | fV | fC)) | (s.d[dn] & 0x8000 ? fN : 0) | (s.d[dn] & 0xFFFF ? 0 : fZ));
      return;
    }
    if (opm == 4 && mode < 2) {  // SBCD
      if (mode == 0) {
        s.d[dn] = (s.d[dn] & ~0xFFu) | bcdSub(uint8_t(s.d[reg]), uint8_t(s.d[dn]));
      } else {
        const uint8_t src = uint8_t(get(ea(4, reg, 0), 0));
        const Ea e = ea(4, dn, 0);
        set(e, 0, bcdSub(src, uint8_t(get(e, 0))));
      }
      return;
    }
    andOr(op, false);
  }
  void addSub(uint16_t op, bool isSub) {
    const int dn = (op >> 9) & 7, opm = (op >> 6) & 7, mode = (op >> 3) & 7, reg = op & 7;
    if (opm == 3 || opm == 7) {  // ADDA / SUBA
      const int sz = opm == 3 ? 1 : 2;
      uint32_t v = get(ea(mode, reg, sz), sz);
      if (sz == 1) v = uint32_t(int32_t(int16_t(v)));
      setA(dn, isSub ? s.a[dn] - v : s.a[dn] + v);
      cyc += 4;
      return;
    }
    const int sz = opm & 3;
    if (opm >= 4 && mode < 2) {  // ADDX / SUBX
      if (mode == 0) {
        const uint32_t r = isSub ? sub(s.d[reg], s.d[dn], sz, 2) : add(s.d[reg], s.d[dn], sz, true);
        s.d[dn] = (s.d[dn] & ~maskOf(sz)) | r;
      } else {
        const uint32_t src = get(ea(4, reg, sz), sz);
        const Ea e = ea(4, dn, sz);
        const uint32_t dst = get(e, sz);
        set(e, sz, isSub ? sub(src, dst, sz, 2) : add(src, dst, sz, true));
      }
      return;
    }
    const Ea e = ea(mode, reg, sz);
    if (opm < 4) {
      if (sz == 2) cyc += e.kind == 2 ? 2 : 4;
      const uint32_t src = get(e, sz), r = isSub ? sub(src, s.d[dn], sz) : add(src, s.d[dn], sz);
      s.d[dn] = (s.d[dn] & ~maskOf(sz)) | r;
    } else {
      const uint32_t dst = get(e, sz);
      set(e, sz, isSub ? sub(s.d[dn], dst, sz) : add(s.d[dn], dst, sz));
    }
  }
  void lineB(uint16_t op) {
    const int dn = (op >> 9) & 7, opm = (op >> 6) & 7, mode = (op >> 3) & 7, reg = op & 7;
    if (opm == 3 || opm == 7) {  // CMPA
      const int sz = opm == 3 ? 1 : 2;
      uint32_t v = get(ea(mode, reg, sz), sz);
      if (sz == 1) v = uint32_t(int32_t(int16_t(v)));
      sub(v, s.a[dn], 2, 1);
      cyc += 2;
      return;
    }
    if (opm < 3) {  // CMP
      sub(get(ea(mode, reg, opm), opm), s.d[dn], opm, 1);
      cyc += opm == 2 ? 2 : 0;
      return;
    }
    const int sz = opm & 3;
    if (mode == 1) {  // CMPM
      const uint32_t src = get(ea(3, reg, sz), sz), dst = get(ea(3, dn, sz), sz);
      sub(src, dst, sz, 1);
      return;
    }
    const Ea e = ea(mode, reg, sz);  // EOR
    const uint32_t v = get(e, sz) ^ s.d[dn];
    set(e, sz, v), logic(v, sz);
  }
  void lineC(uint16_t op) {
    const int dn = (op >> 9) & 7, opm = (op >> 6) & 7, mode = (op >> 3) & 7, reg = op & 7;
    if (opm == 3) {  // MULU
      const uint32_t by = get(ea(mode, reg, 1), 1);
      s.d[dn] = (s.d[dn] & 0xFFFF) * by;
      logic(s.d[dn], 2), cyc += uint64_t(34 + 2 * std::popcount(by));
      return;
    }
    if (opm == 7) {  // MULS
      const uint32_t by = get(ea(mode, reg, 1), 1);
      s.d[dn] = uint32_t(int32_t(int16_t(s.d[dn])) * int32_t(int16_t(by)));
      logic(s.d[dn], 2), cyc += uint64_t(34 + 2 * std::popcount((by ^ by << 1) & 0xFFFF));
      return;
    }
    if (opm == 4 && mode < 2) {  // ABCD
      if (mode == 0) {
        s.d[dn] = (s.d[dn] & ~0xFFu) | bcdAdd(uint8_t(s.d[reg]), uint8_t(s.d[dn]));
      } else {
        const uint8_t src = uint8_t(get(ea(4, reg, 0), 0));
        const Ea e = ea(4, dn, 0);
        set(e, 0, bcdAdd(src, uint8_t(get(e, 0))));
      }
      return;
    }
    if (opm >= 5 && mode < 2 && opm < 7 && !(opm == 6 && !mode)) cyc += 2;
    if (opm == 5 && mode == 0) return std::swap(s.d[dn], s.d[reg]);  // EXG
    if (opm == 5 && mode == 1) {
      const uint32_t x = s.a[dn];
      setA(dn, s.a[reg]), setA(reg, x);
      return;
    }
    if (opm == 6 && mode == 1) {
      const uint32_t x = s.d[dn];
      s.d[dn] = s.a[reg], setA(reg, x);
      return;
    }
    andOr(op, true);
  }
  uint32_t shifted(int type, bool left, uint32_t v, int count, int sz) {
    const uint32_t m = maskOf(sz), n = msbOf(sz);
    uint16_t x = uint16_t(s.sr & fX);
    bool c = false, over = false;
    v &= m;
    switch (type) {
      case 0:  // AS
        for (int i = 0; i < count; ++i) {
          if (left) {
            c = v & n;
            const uint32_t r = (v << 1) & m;
            over = over || ((r ^ v) & n);
            v = r;
          } else {
            c = v & 1, v = (v >> 1) | (v & n);
          }
        }
        if (count) x = c ? fX : 0;
        break;
      case 1:  // LS
        for (int i = 0; i < count; ++i) {
          if (left) c = v & n, v = (v << 1) & m;
          else c = v & 1, v >>= 1;
        }
        if (count) x = c ? fX : 0;
        break;
      case 2: {  // ROX
        bool xb = s.sr & fX;
        for (int i = 0; i < count; ++i) {
          if (left) c = v & n, v = ((v << 1) | (xb ? 1 : 0)) & m;
          else c = v & 1, v = (v >> 1) | (xb ? n : 0);
          xb = c;
        }
        c = xb, x = xb ? fX : 0;
        break;
      }
      default:  // RO
        for (int i = 0; i < count; ++i) {
          if (left) c = v & n, v = ((v << 1) | (c ? 1 : 0)) & m;
          else c = v & 1, v = (v >> 1) | (c ? n : 0);
        }
        break;
    }
    s.sr = uint16_t((s.sr & 0xFF00) | x | (c ? fC : 0) | (over ? fV : 0) | (v & n ? fN : 0) | (v ? 0 : fZ));
    return v;
  }
  void shift(uint16_t op) {
    const int sz = (op >> 6) & 3;
    const bool left = op & 0x100;
    if (sz == 3) {  // in memory, by one
      const Ea e = ea((op >> 3) & 7, op & 7, 1);
      set(e, 1, shifted((op >> 9) & 3, left, get(e, 1), 1, 1));
      return;
    }
    const int reg = op & 7;
    int count = (op >> 9) & 7;
    if (op & 0x20) count = int(s.d[count] & 63);
    else if (!count) count = 8;
    const uint32_t v = shifted((op >> 3) & 3, left, s.d[reg], count, sz);
    s.d[reg] = (s.d[reg] & ~maskOf(sz)) | v;
    cyc += uint64_t(2 + 2 * count + (sz == 2 ? 2 : 0));
  }
};

}  // namespace
}  // namespace gamemusic
