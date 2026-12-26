// Running the game's own unpacking code (included in n64_music.cpp). Many games pack their songs in a way only they use. The
// code that unpacks them is in the cartridge: a small copy of the console's processor (whole numbers only, no hardware)
// calls each of the game's functions that could be it, with a packed file and an empty place, until one gives a song.

struct Mips {
  static constexpr uint32_t kRam = 8u << 20, kStop = 0x80000F00;
  const uint8_t* rom = nullptr;
  size_t romSize = 0;
  std::vector<uint8_t> ram = std::vector<uint8_t>(kRam);
  std::vector<std::pair<uint32_t, uint32_t>> undo;  // (place, what was there), to put the memory back
  bool keep = false;
  int64_t r[32] = {}, hi = 0, lo = 0;
  uint32_t pc = 0;
  uint64_t steps = 0;
  bool fault = false;
  // The console's system software is not run: a call that asks for a piece of the cartridge gets it at once, and a call
  // that ends up waiting for something (it switches interrupts off, then goes round and round) comes back with 0.
  struct Call { uint32_t back; int64_t s[8], sp, fp, ra; uint64_t at; };
  std::vector<Call> calls;
  size_t systemDepth = 0;
  uint64_t systemAt = 0;

  uint32_t word(uint32_t a) { const uint32_t m = a & 0x1FFFFFFF; return a >= 0x80000000 && a < 0xC0000000 && m + 4 <= kRam && !(a & 3) ? be32(ram.data() + m) : 0; }
  bool piece(uint32_t from, uint32_t to, uint32_t n) {
    from &= 0x0FFFFFFF;
    if (from < 0x40 || n < 1 || n > (2u << 20) || size_t(from) + n > romSize || to < 0x80000000 || to >= 0xC0000000 || (to & 0x1FFFFFFF) + n > kRam) return false;
    for (uint32_t i = 0; i < n; i += 4) {
      const uint32_t k = std::min<uint32_t>(4, n - i);
      uint8_t* p = write(to + i, k);
      std::memcpy(p, rom + from + i, k);
    }
    return true;
  }
  // osPiStartDma(message, priority, 0, from, to, size, queue) and osEPiStartDma(handle, message, 0).
  bool asksForPiece() {
    if (r[6] != 0) return false;
    const uint32_t sp = uint32_t(r[29]);
    if (uint64_t(r[5]) <= 1 && word(sp + 24) >= 0x80000000 && piece(uint32_t(r[7]), word(sp + 16), word(sp + 20))) return true;
    const uint32_t m = uint32_t(r[5]);
    return m >= 0x80000000 && m < 0xC0000000 && (word(m + 8) >> 28 & 0xD) == 8 && piece(word(m + 12), word(m + 8), word(m + 16));
  }

  // 0x80000000: 8 MB of memory; 0x90000000: the cartridge as it lies, to read from.
  const uint8_t* read(uint32_t a, uint32_t n) {
    if (const uint32_t m = a & 0x1FFFFFFF; a >= 0x80000000 && a < 0xC0000000) {
      if (m + n <= kRam) return ram.data() + m;
      if (m >= 0x10000000 && m - 0x10000000 + n <= romSize) return rom + (m - 0x10000000);
    }
    fault = true;
    static const uint8_t zero[8] = {};
    return zero;
  }
  uint8_t* write(uint32_t a, uint32_t n) {
    const uint32_t m = a & 0x1FFFFFFF;
    static uint8_t nowhere[8];
    if (a < 0x80000000 || a >= 0xC0000000 || m + n > kRam) { fault = true; return nowhere; }
    if (!keep) for (uint32_t w = m & ~3u; w < m + n; w += 4) undo.emplace_back(w, be32(ram.data() + w));
    return ram.data() + m;
  }
  void back() {
    for (size_t i = undo.size(); i-- > 0;) {
      uint8_t* p = ram.data() + undo[i].first;
      const uint32_t v = undo[i].second;
      p[0] = uint8_t(v >> 24), p[1] = uint8_t(v >> 16), p[2] = uint8_t(v >> 8), p[3] = uint8_t(v);
    }
    undo.clear();
  }

  // Runs until the function returns (true), does something a plain function does not, or `most` steps are over.
  bool landing = false;
  bool run(uint32_t function, uint64_t most) {
    landing = false;
    pc = function, fault = false, steps = 0;
    r[31] = int32_t(kStop);
    calls.clear(), systemDepth = 0;
    uint32_t next = pc + 4;
    auto sx = [](uint64_t v) { return int64_t(int32_t(uint32_t(v))); };
    auto comeBack = [&] {
      const Call c = calls.back();
      calls.pop_back();
      for (int i = 0; i < 8; ++i) r[16 + i] = c.s[i];
      r[29] = c.sp, r[30] = c.fp, r[2] = r[3] = 0;
      pc = c.back, next = pc + 4, systemDepth = 0;
    };
    while (steps++ < most) {
      if (pc == kStop) return true;
      while (!calls.empty() && pc == calls.back().back) {
        calls.pop_back();
        if (calls.size() + 1 < systemDepth) systemDepth = 0;
      }
      if (systemDepth && steps - systemAt > 400 && calls.size() + 1 >= systemDepth && !calls.empty()) {
        while (calls.size() > std::max<size_t>(1, systemDepth - 1)) calls.pop_back();
        comeBack();
        continue;
      }
      if (pc & 3) return false;
      const uint32_t op = be32(read(pc, 4));
      if (fault) return false;
      const uint32_t rs = op >> 21 & 31, rt = op >> 16 & 31, rd = op >> 11 & 31, sa = op >> 6 & 31;
      const int64_t imm = int16_t(op & 0xFFFF);
      const uint32_t uimm = op & 0xFFFF, here = pc;
      uint32_t after = next + 4;
      bool skip = false, called = false;
      auto branch = [&](bool yes, bool likely) { if (yes) after = here + 4 + uint32_t(imm << 2); else if (likely) skip = true; };
      const uint32_t at = uint32_t(r[rs] + imm);
      auto set = [&](uint32_t n, int64_t v) { if (n) r[n] = v; };
      switch (op >> 26) {
        case 0:
          switch (op & 63) {
            case 0x00: set(rd, sx(uint64_t(r[rt]) << sa)); break;
            case 0x02: set(rd, sx(uint32_t(r[rt]) >> sa)); break;
            case 0x03: set(rd, int32_t(r[rt]) >> sa); break;
            case 0x04: set(rd, sx(uint32_t(r[rt]) << (r[rs] & 31))); break;
            case 0x06: set(rd, sx(uint32_t(r[rt]) >> (r[rs] & 31))); break;
            case 0x07: set(rd, int32_t(r[rt]) >> (r[rs] & 31)); break;
            case 0x08: after = uint32_t(r[rs]); break;
            case 0x09: { const uint32_t to = uint32_t(r[rs]); set(rd, int32_t(here + 8)), after = to, called = true; break; }
            case 0x0F: break;
            case 0x10: set(rd, hi); break;
            case 0x11: hi = r[rs]; break;
            case 0x12: set(rd, lo); break;
            case 0x13: lo = r[rs]; break;
            case 0x14: set(rd, int64_t(uint64_t(r[rt]) << (r[rs] & 63))); break;
            case 0x16: set(rd, int64_t(uint64_t(r[rt]) >> (r[rs] & 63))); break;
            case 0x17: set(rd, r[rt] >> (r[rs] & 63)); break;
            case 0x18: { const int64_t v = int64_t(int32_t(r[rs])) * int32_t(r[rt]); lo = sx(uint64_t(v)), hi = sx(uint64_t(v) >> 32); break; }
            case 0x19: { const uint64_t v = uint64_t(uint32_t(r[rs])) * uint32_t(r[rt]); lo = sx(v), hi = sx(v >> 32); break; }
            case 0x1A: if (const int32_t b = int32_t(r[rt]), a = int32_t(r[rs]); b && !(b == -1 && a == INT32_MIN)) lo = a / b, hi = a % b; break;
            case 0x1B: if (const uint32_t b = uint32_t(r[rt]), a = uint32_t(r[rs]); b) lo = sx(a / b), hi = sx(a % b); break;
            case 0x20: case 0x21: set(rd, sx(uint64_t(r[rs] + r[rt]))); break;
            case 0x22: case 0x23: set(rd, sx(uint64_t(r[rs] - r[rt]))); break;
            case 0x24: set(rd, r[rs] & r[rt]); break;
            case 0x25: set(rd, r[rs] | r[rt]); break;
            case 0x26: set(rd, r[rs] ^ r[rt]); break;
            case 0x27: set(rd, ~(r[rs] | r[rt])); break;
            case 0x2A: set(rd, r[rs] < r[rt]); break;
            case 0x2B: set(rd, uint64_t(r[rs]) < uint64_t(r[rt])); break;
            case 0x2C: case 0x2D: set(rd, r[rs] + r[rt]); break;
            case 0x2E: case 0x2F: set(rd, r[rs] - r[rt]); break;
            case 0x38: set(rd, int64_t(uint64_t(r[rt]) << sa)); break;
            case 0x3A: set(rd, int64_t(uint64_t(r[rt]) >> sa)); break;
            case 0x3B: set(rd, r[rt] >> sa); break;
            case 0x3C: set(rd, int64_t(uint64_t(r[rt]) << (sa + 32))); break;
            case 0x3E: set(rd, int64_t(uint64_t(r[rt]) >> (sa + 32))); break;
            case 0x3F: set(rd, r[rt] >> (sa + 32)); break;
            case 0x30: case 0x31: case 0x32: case 0x33: case 0x34: case 0x36: break;  // traps
            default: return false;
          }
          break;
        case 1:
          if ((rt & 0x1C) == 0x10) set(31, int32_t(here + 8));
          if ((rt & 0x0C) != 0 && (rt & 0x1C) != 0x10) return false;
          branch(rt & 1 ? r[rs] >= 0 : r[rs] < 0, rt & 2);
          break;
        case 2: after = (here & 0xF0000000) | (op & 0x3FFFFFF) << 2; break;
        case 3: set(31, int32_t(here + 8)), after = (here & 0xF0000000) | (op & 0x3FFFFFF) << 2, called = true; break;
        case 4: branch(r[rs] == r[rt], false); break;
        case 5: branch(r[rs] != r[rt], false); break;
        case 6: branch(r[rs] <= 0, false); break;
        case 7: branch(r[rs] > 0, false); break;
        case 0x14: branch(r[rs] == r[rt], true); break;
        case 0x15: branch(r[rs] != r[rt], true); break;
        case 0x16: branch(r[rs] <= 0, true); break;
        case 0x17: branch(r[rs] > 0, true); break;
        case 0x08: case 0x09: set(rt, sx(uint64_t(r[rs] + imm))); break;
        case 0x0A: set(rt, r[rs] < imm); break;
        case 0x0B: set(rt, uint64_t(r[rs]) < uint64_t(imm)); break;
        case 0x0C: set(rt, r[rs] & uimm); break;
        case 0x0D: set(rt, r[rs] | uimm); break;
        case 0x0E: set(rt, r[rs] ^ uimm); break;
        case 0x0F: set(rt, int32_t(uimm << 16)); break;
        case 0x18: case 0x19: set(rt, r[rs] + imm); break;
        case 0x20: set(rt, int8_t(*read(at, 1))); break;
        case 0x24: set(rt, *read(at, 1)); break;
        case 0x21: if (at & 1) return false; set(rt, s16(read(at, 2))); break;
        case 0x25: if (at & 1) return false; set(rt, u16(read(at, 2))); break;
        case 0x23: if (at & 3) return false; set(rt, int32_t(be32(read(at, 4)))); break;
        case 0x27: if (at & 3) return false; set(rt, be32(read(at, 4))); break;
        case 0x22: { const uint32_t w = be32(read(at & ~3u, 4)), s = (at & 3) * 8; set(rt, int32_t((w << s) | (uint32_t(r[rt]) & ((1u << s) - 1)))); break; }
        case 0x26: { const uint32_t w = be32(read(at & ~3u, 4)), s = (3 - (at & 3)) * 8; set(rt, int32_t((w >> s) | (s ? uint32_t(r[rt]) & ~(0xFFFFFFFFu >> s) : 0))); break; }
        case 0x37: if (at & 7) return false; { const uint8_t* p = read(at, 8); set(rt, int64_t(uint64_t(be32(p)) << 32 | be32(p + 4))); } break;
        case 0x28: *write(at, 1) = uint8_t(r[rt]); break;
        case 0x29: { if (at & 1) return false; uint8_t* p = write(at, 2); p[0] = uint8_t(r[rt] >> 8), p[1] = uint8_t(r[rt]); break; }
        case 0x2B: { if (at & 3) return false; uint8_t* p = write(at, 4); for (int i = 0; i < 4; ++i) p[i] = uint8_t(r[rt] >> (24 - i * 8)); break; }
        case 0x2A: { uint8_t* p = write(at & ~3u, 4); for (uint32_t i = at & 3, k = 0; i < 4; ++i, ++k) p[i] = uint8_t(r[rt] >> (24 - k * 8)); break; }
        case 0x2E: { uint8_t* p = write(at & ~3u, 4); for (int i = int(at & 3), k = 0; i >= 0; --i, ++k) p[i] = uint8_t(r[rt] >> (k * 8)); break; }
        case 0x3F: { if (at & 7) return false; uint8_t* p = write(at, 8); for (int i = 0; i < 8; ++i) p[i] = uint8_t(uint64_t(r[rt]) >> (56 - i * 8)); break; }
        case 0x2F: break;  // cache
        case 0x10:  // the system's own registers: this is one of its functions
          if (rs == 0) set(rt, 0);
          if (op == 0x42000018 || calls.empty()) return false;
          if (!systemDepth || calls.size() < systemDepth) systemDepth = calls.size(), systemAt = steps;
          break;
        default: return false;
      }
      if (fault) return false;
      if (landing) {
        // (The delay slot is done: this is the first moment of a call.)
        landing = false;
        if (asksForPiece()) { r[2] = 0, pc = uint32_t(r[31]), next = pc + 4; if (!calls.empty()) calls.pop_back(); continue; }
        if (fault) return false;
      }
      if (called) {
        if (calls.size() > 64) return false;
        Call c{here + 8, {}, r[29], r[30], r[31], steps};
        for (int i = 0; i < 8; ++i) c.s[i] = r[16 + i];
        calls.push_back(c);
        landing = true;
      }
      if (skip) pc = here + 8, next = pc + 4;
      else pc = next, next = after;
    }
    return false;
  }
};

// Where the game's code lies in memory: how far its functions' places in the cartridge are from where its calls point.
struct CodePart { uint32_t base; size_t from, to; };  // memory place of the cartridge's byte 0 (may wrap), and the stretch it holds for

std::vector<CodePart> codeParts(const uint8_t* d, size_t size) {
  std::vector<CodePart> parts;
  constexpr size_t kBlock = 0x40000;
  size = std::min<size_t>(size, 0x800000);
  std::vector<uint32_t> starts, calls;
  for (size_t at = 0x1000; at + 0x400 < size; at += kBlock) {
    const size_t end = std::min(size, at + kBlock);
    starts.clear(), calls.clear();
    for (size_t o = at; o + 4 <= end; o += 4) {
      const uint32_t w = be32(d + o);
      if ((w >> 16) == 0x27BD && (w & 0x8000)) starts.push_back(uint32_t(o));
      else if (w >> 26 == 3) calls.push_back(0x80000000 | (w & 0x3FFFFFF) << 2);
    }
    if (starts.size() < 20 || calls.size() < 40) continue;
    std::sort(calls.begin(), calls.end());
    calls.erase(std::unique(calls.begin(), calls.end()), calls.end());
    std::unordered_map<uint32_t, int> votes;
    for (uint32_t c : calls) for (uint32_t s : starts) ++votes[c - s];
    uint32_t base = 0;
    int most = 0;
    for (const auto& [b, n] : votes) if (n > most) most = n, base = b;
    if (most < 12 || most * 8 < int(std::min(calls.size(), starts.size()))) continue;
    if (!parts.empty() && parts.back().base == base) parts.back().to = end;
    else parts.push_back({base, at, end});
  }
  return parts;
}

// Functions that could unpack something: they read bytes and write bytes in a loop, and use no floating point or hardware.
std::vector<uint32_t> unpackers(const uint8_t* d, const CodePart& part) {
  std::set<uint32_t> starts;
  for (size_t o = part.from; o + 4 <= part.to; o += 4) {
    const uint32_t w = be32(d + o);
    if (w >> 26 == 3) {
      const uint32_t to = 0x80000000 | (w & 0x3FFFFFF) << 2;
      if (to - part.base >= part.from && to - part.base < part.to) starts.insert(to - part.base);
    }
    if (w == 0x03E00008 && o + 12 <= part.to) starts.insert(uint32_t(o + 8));  // what follows a function's end
  }
  std::vector<uint32_t> out;
  for (uint32_t s : starts) {
    int loads = 0, stores = 0, loops = 0;
    bool bad = false;
    for (size_t o = s; o < s + 0x1400 && o + 4 <= part.to; o += 4) {
      const uint32_t w = be32(d + o), op = w >> 26;
      if (op == 0x10 || op == 0x11 || op == 0x12 || op == 0x31 || op == 0x35 || op == 0x39 || op == 0x3D) { bad = true; break; }
      loads += op == 0x20 || op == 0x24 || op == 0x21 || op == 0x25, stores += op == 0x28;
      if (((op >= 4 && op <= 7) || (op >= 0x14 && op <= 0x17) || op == 1) && (w & 0x8000)) ++loops;
      if (w == 0x03E00008 && loads && stores) break;
      if (w == 0x03E00008 && o > s + 0x40 && !loads) break;
    }
    if (!bad && loads && stores && loops) out.push_back(uint32_t(s));
  }
  return out;
}
