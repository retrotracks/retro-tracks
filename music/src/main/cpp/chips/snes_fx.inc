// The Super FX: the drawing processor in the cartridges of Star Fox, Yoshi's Island and Doom. Part of SnesMachine::Inside (snes.cpp).
// Nobody looks at the picture here, so points are only counted, not drawn. But the games wait for its answers, keep their
// lists in its memory and are called by it when it is done, so everything else is worked out as the chip does.
// Written from the published descriptions of the chip.

  // The cartridge as this processor sees it, and its memory (`big`).
  uint8_t fxSees(uint32_t bank, uint16_t at) {
    if (bank < 0x40) return rom[romAt((bank & 0x3F) << 15 | (at & 0x7FFF))];
    if (bank < 0x60) return rom[romAt((bank & 0x1F) << 16 | at)];
    return bank >= 0x70 && bank < 0x72 ? *share((bank & 1) << 16 | at) : 0;
  }
  void fxTakes(uint32_t clocks) { s.fx.clock += clocks; }
  uint8_t fxCode(uint16_t at) {
    Drawer& f = s.fx;
    const uint16_t in = uint16_t(at - f.cacheAt);
    if (in < 512) {  // its own fast copy, sixteen bytes at a time
      if (!(f.cached >> (in >> 4) & 1)) {
        for (int i = 0; i < 16; ++i) f.cache[(in & 0x1F0) + i] = fxSees(f.codeBank, uint16_t(((f.cacheAt + (in & 0x1F0)) & 0xFFF0) + i));
        f.cached |= 1u << (in >> 4);
        fxTakes(f.quick ? 80 : 96);
      } else fxTakes(f.quick ? 1 : 2);
      return f.cache[in];
    }
    fxTakes(f.quick ? 5 : 6);
    return fxSees(f.codeBank, at);
  }
  // One instruction is always fetched ahead: the one after a jump still runs.
  uint8_t fxNext() {
    Drawer& f = s.fx;
    const uint8_t was = f.ahead;
    f.ahead = fxCode(++f.r[15]);
    f.jumped = false;
    return was;
  }
  void fxSet(int n, uint16_t v) {
    s.fx.r[n] = v;
    if (n == 15) s.fx.jumped = true;
  }
  void fxPlain() { Drawer& f = s.fx; f.with = f.one = f.two = false, f.from = f.to = 0; }
  uint8_t fxRam(uint16_t at) { fxTakes(s.fx.quick ? 5 : 6); return *share(uint32_t(s.fx.ramBank) << 16 | at); }
  void fxRam(uint16_t at, uint8_t v) { fxTakes(2); *share(uint32_t(s.fx.ramBank) << 16 | at) = v; }
  uint8_t fxRom() { fxTakes(2); return fxSees(s.fx.romBank, s.fx.r[14]); }
  void fxForget() { s.fx.cached = 0; }
  uint8_t fxColour(uint8_t v) const {
    if (s.fx.how & 4) return uint8_t((s.fx.colour & 0xF0) | v >> 4);
    if (s.fx.how & 8) return uint8_t((s.fx.colour & 0xF0) | (v & 15));
    return v;
  }

  void fxStep() {
    Drawer& f = s.fx;
    const uint8_t op = f.ahead;
    f.ahead = fxCode(f.r[15]);
    f.jumped = false;
    const int n = op & 15;
    const uint16_t a = f.r[f.from];
    auto put = [&](uint16_t v) { fxSet(f.to, v); };
    auto marks = [&](uint16_t v) { f.s = v & 0x8000, f.z = !v; };
    auto done = [&](uint16_t v) { put(v), marks(v), fxPlain(); };
    auto jump = [&](bool yes) { const int8_t by = int8_t(fxNext()); if (yes) fxSet(15, uint16_t(f.r[15] + by)); };
    switch (op >> 4) {
      case 0x0:
        switch (n) {
          case 0x0:
            f.on = false, f.ahead = 1;
            if (!(f.set & 0x80)) f.calls = true;
            fxPlain();
            break;
          case 0x1: fxPlain(); break;
          case 0x2:
            if (f.cacheAt != (f.r[15] & 0xFFF0)) f.cacheAt = f.r[15] & 0xFFF0, fxForget();
            fxPlain();
            break;
          case 0x3: f.c = a & 1, done(uint16_t(a >> 1)); break;
          case 0x4: { const uint16_t v = uint16_t(a << 1 | f.c); f.c = a & 0x8000, done(v); break; }
          case 0x5: jump(true); break;
          case 0x6: jump(f.s == f.v); break;
          case 0x7: jump(f.s != f.v); break;
          case 0x8: jump(!f.z); break;
          case 0x9: jump(f.z); break;
          case 0xA: jump(!f.s); break;
          case 0xB: jump(f.s); break;
          case 0xC: jump(!f.c); break;
          case 0xD: jump(f.c); break;
          case 0xE: jump(!f.v); break;
          default: jump(f.v); break;
        }
        break;
      case 0x1:
        if (f.with) fxSet(n, a), fxPlain();
        else f.to = uint8_t(n);
        break;
      case 0x2: f.from = f.to = uint8_t(n), f.with = true; break;
      case 0x3:
        if (n < 12) {
          f.ramAt = f.r[n];
          fxRam(f.ramAt, uint8_t(a));
          if (!f.one) fxRam(f.ramAt ^ 1, uint8_t(a >> 8));
          fxPlain();
        } else if (n == 12) {
          --f.r[12], marks(f.r[12]);
          if (!f.z) fxSet(15, f.r[13]);
          fxPlain();
        } else {
          f.with = false;
          if (n & 1) f.one = true;
          if (n & 2) f.two = true;
        }
        break;
      case 0x4:
        if (n < 12) {
          f.ramAt = f.r[n];
          uint16_t v = fxRam(f.ramAt);
          if (!f.one) v = uint16_t(v | fxRam(f.ramAt ^ 1) << 8);
          put(v), fxPlain();
        } else if (n == 12) {
          if (!f.one) ++f.r[1], fxTakes(4), fxPlain();  // a point
          else done(0);
        } else if (n == 13) done(uint16_t(a >> 8 | a << 8));
        else if (n == 14) {
          if (!f.one) f.colour = fxColour(uint8_t(a)); else f.how = uint8_t(a);
          fxPlain();
        } else done(uint16_t(~a));
        break;
      case 0x5: {
        const uint16_t b = f.two ? uint16_t(n) : f.r[n];
        const uint32_t v = uint32_t(a) + b + (f.one ? f.c : 0);
        f.v = ~(a ^ b) & (b ^ v) & 0x8000, f.c = v >= 0x10000;
        done(uint16_t(v));
        break;
      }
      case 0x6: {
        const uint16_t b = !f.two || f.one ? f.r[n] : uint16_t(n);
        const int32_t v = int32_t(a) - b - (!f.two && f.one ? !f.c : 0);
        f.v = (a ^ b) & (a ^ v) & 0x8000, f.c = v >= 0, marks(uint16_t(v));
        if (!f.two || !f.one) put(uint16_t(v));
        fxPlain();
        break;
      }
      case 0x7:
        if (!n) {
          const uint16_t v = uint16_t((f.r[7] & 0xFF00) | f.r[8] >> 8);
          put(v), f.v = v & 0xC0C0, f.s = v & 0x8080, f.c = v & 0xE0E0, f.z = v & 0xF0F0;
          fxPlain();
        } else {
          const uint16_t b = f.two ? uint16_t(n) : f.r[n];
          done(uint16_t(a & (f.one ? ~b : b)));
        }
        break;
      case 0x8: {
        const uint16_t b = f.two ? uint16_t(n) : f.r[n];
        if (!(f.set & 0x20)) fxTakes(f.quick ? 1 : 2);
        done(f.one ? uint16_t(uint8_t(a) * uint8_t(b)) : uint16_t(int8_t(a) * int8_t(b)));
        break;
      }
      case 0x9:
        if (n == 0) fxRam(f.ramAt, uint8_t(a)), fxRam(f.ramAt ^ 1, uint8_t(a >> 8)), fxPlain();
        else if (n < 5) f.r[11] = uint16_t(f.r[15] + n), fxPlain();
        else if (n == 5) done(uint16_t(int8_t(a)));
        else if (n == 6) f.c = a & 1, done(uint16_t(f.one && a == 0xFFFF ? 0 : int16_t(a) >> 1));
        else if (n == 7) { const uint16_t v = uint16_t(f.c << 15 | a >> 1); f.c = a & 1, done(v); }
        else if (n < 14) {
          if (!f.one) fxSet(15, f.r[n]);
          else f.codeBank = f.r[n] & 0x7F, fxSet(15, a), f.cacheAt = f.r[15] & 0xFFF0, fxForget();
          fxPlain();
        } else if (n == 14) { put(a & 0xFF), f.s = a & 0x80, f.z = !(a & 0xFF), fxPlain(); }
        else {
          const uint32_t v = uint32_t(int32_t(int16_t(a)) * int16_t(f.r[6]));
          fxTakes((f.set & 0x20 ? 3 : 7) * (f.quick ? 1 : 2));
          if (f.one) f.r[4] = uint16_t(v);
          f.c = v & 0x8000;
          done(uint16_t(v >> 16));
        }
        break;
      case 0xA: case 0xF: {
        // A number that follows, or a word of its memory: a short place (A) or a whole one (F).
        const bool whole = op >= 0xF0;
        if (f.one || f.two) {
          f.ramAt = whole ? fxNext() : uint16_t(fxNext() << 1);
          if (whole) f.ramAt = uint16_t(f.ramAt | fxNext() << 8);
          if (f.one) { const uint8_t l = fxRam(f.ramAt); fxSet(n, uint16_t(l | fxRam(f.ramAt ^ 1) << 8)); }
          else fxRam(f.ramAt, uint8_t(f.r[n])), fxRam(f.ramAt ^ 1, uint8_t(f.r[n] >> 8));
        } else if (whole) { const uint8_t l = fxNext(); fxSet(n, uint16_t(l | fxNext() << 8)); }
        else fxSet(n, uint16_t(int8_t(fxNext())));
        fxPlain();
        break;
      }
      case 0xB:
        if (!f.with) f.from = uint8_t(n);
        else { const uint16_t v = f.r[n]; f.v = v & 0x80, done(v); }
        break;
      case 0xC:
        if (!n) put(a >> 8), f.s = a & 0x8000, f.z = !(a >> 8), fxPlain();
        else { const uint16_t b = f.two ? uint16_t(n) : f.r[n]; done(uint16_t(f.one ? a ^ b : a | b)); }
        break;
      case 0xD:
        if (n < 15) fxSet(n, uint16_t(f.r[n] + 1)), marks(f.r[n]);
        else if (!f.two) f.colour = fxColour(fxRom());
        else if (!f.one) f.ramBank = a & 1;
        else f.romBank = a & 0x7F;
        fxPlain();
        break;
      default:
        if (n < 15) fxSet(n, uint16_t(f.r[n] - 1)), marks(f.r[n]);
        else {
          const uint8_t v = fxRom();
          put(!f.two ? f.one ? uint16_t(v << 8 | (a & 0xFF)) : v : f.one ? uint16_t(int8_t(v)) : uint16_t((a & 0xFF00) | v));
        }
        fxPlain();
        break;
    }
    if (!f.jumped) ++f.r[15];
  }

  // It works on until now. (A program waiting for the game goes round in a small loop: that is run as it is.)
  void runFx() {
    Drawer& f = s.fx;
    if (!f.on) { f.clock = s.clock; return; }
    while (f.on && f.clock < s.clock) fxStep();
  }

  uint8_t fxIo(uint16_t r) {
    runFx();
    Drawer& f = s.fx;
    if (r >= 0x3100) return f.cache[(r - 0x3100 + f.cacheAt) & 511];
    if (r < 0x3020) return uint8_t(f.r[r >> 1 & 15] >> (r & 1) * 8);
    switch (r) {
      case 0x3030: return uint8_t(f.z << 1 | f.c << 2 | f.s << 3 | f.v << 4 | f.on << 5);
      case 0x3031: { const uint8_t v = uint8_t(f.one | f.two << 1 | f.with << 4 | f.calls << 7); f.calls = false; return v; }
      case 0x3034: return f.codeBank;
      case 0x3036: return f.romBank;
      case 0x303B: return 4;
      case 0x303C: return f.ramBank;
      case 0x303E: return uint8_t(f.cacheAt);
      case 0x303F: return uint8_t(f.cacheAt >> 8);
      default: return s.open;
    }
  }
  void fxIo(uint16_t r, uint8_t v) {
    runFx();
    Drawer& f = s.fx;
    if (r >= 0x3100) {
      const uint16_t at = uint16_t((r - 0x3100 + f.cacheAt) & 511);
      f.cache[at] = v;
      if ((at & 15) == 15) f.cached |= 1u << (at >> 4);
      return;
    }
    if (r < 0x3020) {
      uint16_t& to = f.r[r >> 1 & 15];
      if (!(r & 1)) { to = uint16_t((to & 0xFF00) | v); return; }
      to = uint16_t((to & 0xFF) | v << 8);
      if (r == 0x301F) f.on = true, f.clock = s.clock;  // where it is to begin: it goes
      return;
    }
    switch (r) {
      case 0x3030: {
        const bool was = f.on;
        f.z = v & 2, f.c = v & 4, f.s = v & 8, f.v = v & 16, f.on = v & 32;
        if (was && !f.on) f.cacheAt = 0, fxForget();
        if (!was && f.on) f.clock = s.clock;
        break;
      }
      case 0x3031: f.one = v & 1, f.two = v & 2, f.with = v & 16, f.calls = v & 128; break;
      case 0x3034: f.codeBank = v & 0x7F, fxForget(); break;
      case 0x3037: f.set = v; break;
      case 0x3039: f.quick = v & 1; break;
      default: break;
    }
  }
