  // Included by nes.cpp, inside the class: which part of the cartridge lies where, and the boards' own counters.

  // Which bank lies where, from what the game last told its board.
  void lay() {
    const int last = int(banks_) - 1;
    int at[4] = {0, 1, last - 1, last};
    const uint8_t* m = s.map;
    auto whole = [&](int b) { for (int i = 0; i < 4; ++i) at[i] = b * 4 + i; };
    auto half = [&](int where, int b) { at[where] = b * 2, at[where + 1] = b * 2 + 1; };
    switch (board_) {
      case 0: case 3: case 13: case 87: case 185: case 184:
        half(2, banks_ > 2 ? 1 : 0);
        break;
      case 105:  // (Nintendo World Championships: its first 32 KB until it was woken, then one of four, or an MMC1's further up)
        if (m[6] < 2) whole(0);
        else if (!(m[1] & 8)) whole(m[1] >> 1 & 3);
        else if (!(m[0] & 8)) whole(((m[2] & 7) | 8) >> 1);
        else if (m[0] & 4) half(0, (m[2] & 7) | 8), half(2, 15);
        else half(0, 8), half(2, (m[2] & 7) | 8);
        break;
      case 1: case 155: {
        const int outer = banks_ > 32 ? (m[1] & 0x10) : 0, b = (m[2] & 15) | outer;
        if (!(m[0] & 8)) whole(b >> 1);
        else if (m[0] & 4) half(0, b), half(2, banks_ > 32 ? 15 | outer : last >> 1);
        else half(0, outer), half(2, b);
        break;
      }
      case 180: half(0, 0), half(2, m[0]); break;
      case 97: half(0, last >> 1), half(2, m[0]); break;
      case 7: case 11: case 34: case 66: case 140: case 77: case 96: case 113: case 79: case 146: whole(m[0]); break;
      case 4: case 118: case 119: case 206: case 76: case 88: case 95: case 154: {
        const bool turned = (m[0] & 0x40) && (board_ == 4 || board_ == 118 || board_ == 119);
        at[turned ? 2 : 0] = m[1] & 0x3F, at[1] = m[2] & 0x3F, at[turned ? 0 : 2] = last - 1;
        const int o = m[5];
        if (around_ == 47) for (int& b : at) b = (b & 15) | (o & 1) << 4;
        else if (around_ == 37) for (int& b : at) b = o & 4 ? (b & 15) | 16 : (b & 7) | ((o & 3) == 3 ? 8 : 0);
        else if (around_ == 115 && (o & 0x80)) o & 0x20 ? whole((o & 15) >> 1) : half(0, o & 15);
        break;
      }
      case 64: {
        const bool turned = m[0] & 0x40;
        at[0] = turned ? m[3] : m[1], at[1] = turned ? m[1] : m[2], at[2] = turned ? m[2] : m[3];
        break;
      }
      case 5: {
        const int b1 = m[1] & 0x7F, b2 = m[2] & 0x7F, b3 = m[3] & 0x7F, b4 = m[4] & 0x7F;
        switch (m[0] & 3) {
          case 0: for (int i = 0; i < 4; ++i) at[i] = (b4 & ~3) + i; break;
          case 1: at[0] = b2 & ~1, at[1] = b2 | 1, at[2] = b4 & ~1, at[3] = b4 | 1; break;
          case 2: at[0] = b2 & ~1, at[1] = b2 | 1, at[2] = b3, at[3] = b4; break;
          default: at[0] = b1, at[1] = b2, at[2] = b3, at[3] = b4;
        }
        break;
      }
      case 9: at[0] = m[0] & 15, at[1] = last - 2; break;
      case 21: case 22: case 23: case 25: case 32:
        at[0] = m[4] & 2 ? last - 1 : m[0], at[1] = m[1], at[2] = m[4] & 2 ? m[0] : last - 1;
        break;
      case 24: case 26: half(0, m[0]), at[2] = m[2]; break;
      case 33: case 48: at[0] = m[0], at[1] = m[1]; break;
      case 18: case 19: case 210: case 65: case 69: case 75: case 80: case 82: case 85:
        at[0] = m[0], at[1] = m[1], at[2] = m[2];
        break;
      case 92: half(0, 0), half(2, m[0]); break;
      case 86: whole(m[0]); break;
      case 153: half(0, (m[0] & 15) | m[1] << 4), half(2, 15 | m[1] << 4); break;
      case 68: half(0, m[0]); if (banks_ == 18) half(0, m[0] & 8 ? m[0] & 7 : 8), half(2, 7); break;  // (18: with the little cartridge on top)
      case 188: half(0, m[0]), half(2, 7); break;
      case 20: at[0] = 1, at[1] = 2, at[2] = 3, at[3] = 4; break;  // the Disk System: its memory, then its BIOS
      default: half(0, m[0]); break;  // 16 KB at 8000, the last 16 KB above
    }
    for (int i = 0; i < 4; ++i) {
      const uint16_t b = uint16_t(((at[i] % int(banks_)) + int(banks_)) % int(banks_));
      const bool moved = b != s.slot[i];
      s.slot[i] = b;
      if (moved && i >= 2) writes_.push_back(bankWrite(i));
    }
  }

  // A counter of clocks that calls once, or again and again.
  void counts(bool on, uint64_t clocks, uint64_t every = 0) {
    s.mapFlag = false, s.mapEvery = every;
    s.mapIrq = on ? s.clock + std::max<uint64_t>(1, clocks) : kNever;
  }
  void nibble(uint8_t& to, bool high, uint8_t v) { to = high ? uint8_t((to & 15) | v << 4) : uint8_t((to & 0xF0) | (v & 15)); }

  // What is written to the cartridge.
  void board(uint16_t a, uint8_t v) {
    uint8_t* m = s.map;
    const bool rom = a >= 0x8000;
    if (around_ && !rom && a >= 0x6000) {
      if (around_ != 115 || !(a & 1)) m[5] = v;
      return lay(), plan();
    }
    // (What pictures there are matters only where a game looks at them to see whether it was copied.)
    if (rom && board_ == 3) m[7] = v & 3;
    else if (rom && board_ == 11) m[7] = v >> 4;
    else if (rom && (board_ == 70 || board_ == 152)) m[7] = v & 15;
    else if (rom && board_ == 66) m[7] = v & 3;
    else if (rom && board_ == 185 && part_ >= 4 && part_ < 8) m[7] = (v & 3) == part_ - 4 ? 0 : 0x80;
    else if (rom && board_ == 185) m[7] = (v & 15) && v != 0x13 ? 0 : 0x80;
    else if (!rom && a >= 0x6000 && board_ == 87) m[7] = uint8_t((v & 1) << 1 | (v >> 1 & 1));
    switch (board_) {
      case 1: case 105: case 155:
        if (!rom) return;
        if (v & 0x80) {
          m[3] = 0, m[4] = 0, m[0] |= 0x0C;
          break;
        }
        m[3] = uint8_t(m[3] | (v & 1) << m[4]);
        if (++m[4] == 5) {
          if (a < 0xA000) m[0] = m[3];
          else if (a < 0xC000) {
            m[1] = s.chr[0] = m[3];
            if (board_ == 105 && m[6] == ((m[1] & 0x10) ? 1 : 0)) ++m[6];
          }
          else if (a < 0xE000) s.chr[1] = m[3];
          else m[2] = m[3] & 15;
          m[3] = m[4] = 0;
        }
        break;
      case 2: if (rom) m[0] = v; break;
      case 30: if (rom) m[0] = v & 31; break;
      case 94: if (rom) m[0] = (v >> 2) & 7; break;
      case 188: if (rom) m[0] = v & 16 ? v & 7 : (v & 15) | 8; break;  // Karaoke Studio: its own songs, or the little cartridge's
      case 71: if (a >= 0xC000) m[0] = v & 15; break;
      case 93: case 89: case 70: case 152: if (rom) m[0] = (v >> 4) & (board_ == 89 ? 7 : 15); break;
      case 72: case 92: if (rom && (v & 0x80)) m[0] = v & 15; break;
      case 78: case 97: case 180: case 7: case 77: if (rom) m[0] = v & 15; break;
      case 11: case 96: if (rom) m[0] = v & 3; break;
      case 34: if (rom || a == 0x7FFD) m[0] = v & 15; break;
      case 66: if (rom) m[0] = (v >> 4) & 3; break;
      case 140: if (a >= 0x6000 && !rom) m[0] = (v >> 4) & 3; break;
      case 86: if (a >= 0x6000 && a < 0x7000) m[0] = (v >> 4) & 3; break;
      case 113: case 79: case 146: if (a >= 0x4100 && a < 0x6000 && (a & 0x100)) m[0] = (v >> 3) & 7; break;
      case 4: case 118: case 119: case 206: case 76: case 88: case 95: case 154: case 64:
        if (!rom) return;
        switch (a & 0xE001) {
          case 0x8000: m[0] = v; break;
          case 0x8001:
            if ((m[0] & 7) >= 6 && !(board_ == 64 && (m[0] & 8))) m[(m[0] & 7) - 5] = v;
            else if (board_ == 64 && (m[0] & 15) == 15) m[3] = v;
            else s.chr[m[0] & 7] = v;
            break;
          case 0xC000: s.irq[0] = v; break;
          case 0xC001: s.irq[1] = 0, s.irq[2] = 1; break;
          case 0xE000: s.irq[3] = 0, s.mapFlag = false; break;
          case 0xE001: s.irq[3] = 1; break;
          default: break;
        }
        break;
      case 5:
        if (a == 0x5100) m[0] = v & 3;
        else if (a >= 0x5114 && a <= 0x5117) m[a - 0x5113] = v;
        else if (a == 0x5203) s.irq[0] = v;
        else if (a == 0x5204) s.irq[3] = v >> 7;
        else if (a == 0x5205 || a == 0x5206) s.times[a & 1 ? 0 : 1] = v;
        else if (a >= 0x5C00 && a < 0x6000) s.extra[a - 0x5C00] = v;
        break;
      case 9: case 10: if (a >= 0xA000 && a < 0xB000) m[0] = v & 15; break;
      case 16: case 153: case 157: case 159:
        if (a < (board_ == 153 ? 0x8000 : 0x6000)) return;  // (its memory lies at 6000)
        if ((a & 15) < 8) {
          if (board_ == 153) m[1] = (a & 15) < 4 ? v & 1 : m[1];
          else s.chr[a & 7] = v;
          break;
        }
        switch (a & 15) {
          case 8: m[0] = v & 15; break;
          case 10: counts(v & 1, s.count); break;
          case 11: s.count = (s.count & 0xFF00) | v; break;
          case 12: s.count = (s.count & 0xFF) | uint32_t(v) << 8; break;
          default: break;
        }
        break;
      case 18:
        if ((a & 0xF000) == 0x8000) nibble(m[a >> 1 & 1], a & 1, v);
        else if ((a & 0xF002) == 0x9000) nibble(m[2], a & 1, v);
        else if (a >= 0xA000 && a < 0xE000) nibble(s.chr[((a >> 12) - 10) * 2 + (a >> 1 & 1)], a & 1, v);
        else if ((a & 0xF000) == 0xE000) s.count = (s.count & ~(15u << ((a & 3) * 4))) | uint32_t(v & 15) << ((a & 3) * 4);
        else if ((a & 0xF003) == 0xF000) counts(s.irq[3], s.count);
        else if ((a & 0xF003) == 0xF001) s.irq[3] = v & 1, counts(v & 1, s.count);
        break;
      case 19: case 210:
        if (a >= 0xE000 && a < 0xF800) m[(a - 0xE000) >> 11] = v & 0x3F;
        else if (a >= 0x8000 && a < 0xC000) s.chr[(a - 0x8000) >> 11] = v;
        else if (a >= 0x5000 && a < 0x6000 && board_ == 19) {
          s.count = a < 0x5800 ? (s.count & 0x7F00) | v : (s.count & 0xFF) | uint32_t(v & 0x7F) << 8;
          if (a >= 0x5800) s.irq[3] = v >> 7;
          counts(s.irq[3], 0x8000 - s.count);
        }
        break;
      case 21: case 22: case 23: case 25: {
        if (!rom) return;
        // (The boards differ in which address lines they look at.)
        int low = 0;
        if (board_ == 21) low = ((a >> 1 | a >> 6) & 1) | ((a >> 2 | a >> 7) & 1) << 1;
        else if (board_ == 22) low = (a >> 1 & 1) | (a & 1) << 1;
        else if (board_ == 23) low = ((a | a >> 2) & 1) | ((a >> 1 | a >> 3) & 1) << 1;
        else low = ((a >> 1 | a >> 3) & 1) | ((a | a >> 2) & 1) << 1;
        switch (a & 0xF000) {
          case 0x8000: m[0] = v & 31; break;
          case 0xA000: m[1] = v & 31; break;
          case 0x9000: if (low >= 2 && board_ != 22) m[4] = v; break;
          case 0xF000: if (board_ != 22) vrc(low, v); break;
          default: break;
        }
        break;
      }
      case 24: case 26: {
        const int low = board_ == 24 ? a & 3 : (a & 1) << 1 | (a >> 1 & 1);
        if ((a & 0xF000) == 0x8000) m[0] = v & 15;
        else if ((a & 0xF000) == 0xC000) m[2] = v & 31;
        else if ((a & 0xF000) == 0xF000 && low < 3) vrc(low == 0 ? 4 : low + 1, v);
        break;
      }
      case 85: {
        const bool second = a & 0x18;
        switch (a & 0xF000) {
          case 0x8000: m[second ? 1 : 0] = v & 63; break;
          case 0x9000: if (!second) m[2] = v & 63; break;
          case 0xE000: if (second) vrc(4, v); break;
          case 0xF000: vrc(second ? 3 : 2, v); break;
          default: break;
        }
        break;
      }
      case 73:
        if (a >= 0xF000) m[0] = v & 15;
        else if (rom && a < 0xC000) s.count = (s.count & ~(15u << ((a >> 12 & 3) * 4))) | uint32_t(v & 15) << ((a >> 12 & 3) * 4);
        else if (a >= 0xC000 && a < 0xE000) counts((v & 2) && a < 0xD000, 0x10000 - s.count, 0x10000 - s.count);
        break;
      case 75:
        if ((a & 0xF000) == 0x8000) m[0] = v & 15;
        else if ((a & 0xF000) == 0xA000) m[1] = v & 15;
        else if ((a & 0xF000) == 0xC000) m[2] = v & 15;
        break;
      case 32:
        if ((a & 0xF000) == 0x8000) m[0] = v & 31;
        else if ((a & 0xF000) == 0x9000) m[4] = v;
        else if ((a & 0xF000) == 0xA000) m[1] = v & 31;
        break;
      case 33: case 48:
        if ((a & 0xE003) == 0x8000) m[0] = v & 63;
        else if ((a & 0xE003) == 0x8001) m[1] = v & 63;
        else if ((a & 0xE000) == 0x8000) s.chr[a & 1] = v;
        else if ((a & 0xE000) == 0xA000) s.chr[2 + (a & 3)] = v;
        else if (board_ == 48 && (a & 0xE000) == 0xC000) {
          if ((a & 3) == 0) s.irq[0] = uint8_t(~v);
          else if ((a & 3) == 1) s.irq[1] = 0, s.irq[2] = 1;
          else if ((a & 3) == 2) s.irq[3] = 1;
          else s.irq[3] = 0, s.mapFlag = false;
        }
        break;
      case 65:
        if (a == 0x8000 || a == 0xA000 || a == 0xC000) m[(a - 0x8000) >> 13] = v;
        else if (a == 0x9003) s.irq[3] = v >> 7, counts(v & 0x80, s.count);
        else if (a == 0x9004) counts(s.irq[3], s.count);
        else if (a == 0x9005) s.count = (s.count & 0xFF) | uint32_t(v) << 8;
        else if (a == 0x9006) s.count = (s.count & 0xFF00) | v;
        break;
      case 67:
        if (a >= 0xF800) m[0] = v & 15;
        else if ((a & 0xF800) == 0xC800) {
          s.count = s.irq[4] ? (s.count & 0xFF00) | v : (s.count & 0xFF) | uint32_t(v) << 8;
          s.irq[4] ^= 1;
        } else if ((a & 0xF800) == 0xD800) {
          s.irq[4] = 0, counts(v & 0x10, s.count + 1);
        }
        break;
      case 68: if (a >= 0xF000) m[0] = v & 15; break;
      case 69:
        if ((a & 0xE000) == 0x8000) m[4] = v & 15;
        else if ((a & 0xE000) == 0xA000) {
          if (m[4] >= 9 && m[4] <= 11) m[m[4] - 9] = v & 63;
          else if (m[4] < 8) s.chr[m[4]] = v;
          else if (m[4] == 8) m[5] = v, m[6] = 1;
          else if (m[4] == 13) counts((v & 0x81) == 0x81, s.count + 1, 0x10000);
          else if (m[4] == 14) s.count = (s.count & 0xFF00) | v;
          else if (m[4] == 15) s.count = (s.count & 0xFF) | uint32_t(v) << 8;
        }
        break;
      case 80:
        if (a >= 0x7EF0 && a <= 0x7EF5) s.chr[a - 0x7EF0] = v;
        else if (a >= 0x7EFA && a <= 0x7EFF) m[(a - 0x7EFA) >> 1] = v;
        else if (a == 0x7EF8 || a == 0x7EF9) m[5] = v;
        break;
      case 82: if (a >= 0x7EFA && a <= 0x7EFC) m[a - 0x7EFA] = v >> 2; break;
      default: break;
    }
    lay(), plan();
  }

  // Konami's counter: 0 / 1 the latch's halves, 4 all of it, 2 control, 3 heard.
  void vrc(int what, uint8_t v) {
    if (what < 2) return nibble(s.irq[0], what, v);
    if (what == 4) { s.irq[0] = v; return; }
    if (what == 2) s.irq[4] = v;
    const uint64_t every = uint64_t(double(256 - s.irq[0]) * (s.irq[4] & 4 ? 1.0 : 341.0 / 3));
    if (what == 2) counts(v & 2, every, every);
    else if (!(s.irq[4] & 1)) counts(false, 0);
    else s.mapFlag = false;
  }
