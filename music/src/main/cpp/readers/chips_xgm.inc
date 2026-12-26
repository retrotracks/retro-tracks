// XGM, the music of nearly all homebrew for the Genesis (made with SGDK): no program to be run, but a file of its own for every
// song, lying in the cartridge at a multiple of 256. What it holds (after SGDK's xgmtool, MIT licence):
//   000  63 samples: where in the block below, how long, both in steps of 256 (FFFF, 1: none)
//   0FC  how long the block of samples is, in steps of 256; 0FE  a version; 0FF  1 = 50 pictures a second, 2 = names behind it
//   100  the samples (8 bits with a sign, 14,000 a second), then how long the notes are, then the notes:
//        for every picture its size in bytes (this one too) and orders, each of them written doubled:
//        10-17 tones for the PSG, 18-1B its loudness, 2x / 3x pairs for the YM2612's two halves, 4x keys, 5x a sample (which of the
//        four voices, how urgent; its number, 0 = stop), 6x pairs for the program itself, 7D the picture goes on in the next one,
//        7E back to a place, 7F the end.
// Here they become a VGM file. The four voices of samples are mixed, as the program does it.

struct XgmSong {
  uint32_t at = 0, samples = 0, notes = 0, size = 0;  // in the cartridge; bytes
  int pictures = 0, back = -1;                         // how many; the one it goes back to
  int rate = 60;
  std::string title;
};

// What one picture says; false: it is none. `told` gets every order: which, its bytes.
bool xgmPicture(const std::vector<uint8_t>& rom, uint32_t at, uint32_t end, const std::function<void(int, const uint8_t*, int)>& told, bool& more, bool& over, uint32_t& loop) {
  more = over = false, loop = ~0u;
  const uint32_t until = at + rom[at];
  if (!rom[at] || until > end) return false;
  for (uint32_t a = at + 1; a < until;) {
    if (rom[a] & 1) return false;
    const int order = rom[a] >> 1, x = order & 15;
    int n = 0;
    switch (order >> 4) {
      case 1: n = x & 8 ? (x & 3) + 1 : (x & 7) + 1; break;
      case 2: case 3: case 6: n = 2 * (x + 1); break;
      case 4: n = x + 1; break;
      case 5: n = 1; break;
      case 7: n = x == 14 ? 3 : 0; if (x < 13) return false; break;
      default: return false;
    }
    if (a + 1 + uint32_t(n) > end) return false;
    const uint8_t* p = rom.data() + a + 1;
    if (order == 0x7D) more = true;
    else if (order == 0x7E) loop = uint32_t(p[0] | p[1] << 8 | p[2] << 16), over = true;
    else if (order == 0x7F) over = true;
    else if (told) told(order, p, n);
    if (over) return true;
    a += 1 + uint32_t(n);
    if (a > until) return false;
  }
  return true;
}

bool xgmAt(const std::vector<uint8_t>& rom, uint32_t at, XgmSong& s) {
  if (at + 0x110 > rom.size() || rom[at + 0xFE] > 1 || rom[at + 0xFF] > 7) return false;
  auto word = [&](uint32_t a) { return uint32_t(rom[a] | rom[a + 1] << 8); };
  uint32_t all = 0;
  for (uint32_t i = 0; i < 63; ++i) {
    const uint32_t where = word(at + 4 * i), size = word(at + 4 * i + 2);
    if (where == 0xFFFF && size == 1) continue;
    if (where != all || !size) return false;
    all += size;
  }
  if (all != word(at + 0xFC)) return false;
  const uint32_t head = at + 0x100 + (all << 8);
  if (head + 8 > rom.size()) return false;
  s = XgmSong();
  s.at = at, s.samples = all << 8, s.notes = head + 4, s.size = word(head) | word(head + 2) << 16, s.rate = rom[at + 0xFF] & 1 ? 50 : 60;
  if (s.size < 16 || s.size > (1u << 20) || s.notes + s.size > rom.size()) return false;
  std::unordered_map<uint32_t, int> which;
  const uint32_t end = s.notes + s.size;
  bool over = false;
  for (uint32_t a = s.notes; a < end && !over; a += rom[a]) {
    bool more = false;
    uint32_t loop = ~0u;
    which[a - s.notes] = s.pictures;
    if (!xgmPicture(rom, a, end, nullptr, more, over, loop)) return false;
    if (!more) ++s.pictures;
    if (loop != ~0u) if (const auto w = which.find(loop); w != which.end()) s.back = w->second;
    if (s.pictures > 60 * 660) break;
  }
  if (rom[at + 0xFF] & 2 && end + 8 < rom.size()) {
    // Names: how many bytes, then the song's, the game's, who made it ...
    for (uint32_t a = end + 4; a < rom.size() && a < end + 100 && rom[a] >= 32; ++a) s.title += char(rom[a]);
    std::replace(s.title.begin(), s.title.end(), '_', ' ');
  }
  return s.pictures > 0;
}

std::vector<XgmSong> xgmSongs(const std::vector<uint8_t>& rom) {
  std::vector<XgmSong> all;
  for (uint32_t a = 0x200; a + 0x110 < rom.size();) {
    XgmSong s;
    if (!xgmAt(rom, a, s)) { a += 0x100; continue; }
    all.push_back(s);
    a = (s.notes + s.size + 0xFF) & ~0xFFu;
  }
  // (One of a second only is a sound the converter was used for; a game with nothing else has no music of this kind.)
  return all;
}

ChipSong xgmChipSong(const XgmSong& x) {
  ChipSong s;
  s.number = int(x.at >> 8);
  s.seconds = std::clamp(double(x.pictures) / x.rate, 0.1, 660.0), s.loop = x.back >= 0 ? double(x.back) / x.rate : -1;
  if (s.loop >= s.seconds) s.loop = -1;
  s.music = s.loop >= 0 ? s.seconds - s.loop >= 3 : s.seconds >= 7.5;
  return s;
}

std::vector<uint8_t> xgmVgm(const std::vector<uint8_t>& rom, uint32_t at) {
  XgmSong x;
  std::vector<uint8_t> out;
  if (!xgmAt(rom, at, x)) return out;
  std::vector<uint8_t> notes, dac;  // the file's orders; what the four voices of samples come to
  struct Voice { uint32_t from = 0, to = 0; int urgent = 0; } voices[4];
  const uint32_t end = x.notes + x.size;
  const int64_t picture = 44100 / x.rate;
  constexpr double kStep = 44100.0 / 14000;
  int64_t now = 0;       // in 1/44100 s
  int64_t tick = 0;      // of the samples' own clock
  int n = 0;
  size_t loopAt = 0;
  bool speaking = false, over = false, fresh = true;
  auto put = [&](std::initializer_list<int> bytes) { for (const int b : bytes) notes.push_back(uint8_t(b)); };
  auto wait = [&](int64_t t) {
    while (t > 0) {
      const int64_t w = std::min<int64_t>(t, 65535);
      if (w <= 16) put({int(0x70 + w - 1)});
      else put({0x61, int(w & 255), int(w >> 8)});
      t -= w;
    }
  };
  for (uint32_t a = x.notes; a < end && !over && n < x.pictures; a += rom[a]) {
    if (fresh && n == x.back) {
      loopAt = notes.size();
      const uint32_t p = uint32_t(dac.size());
      put({0xE0, int(p & 255), int(p >> 8 & 255), int(p >> 16 & 255), int(p >> 24)});
    }
    bool more = false;
    uint32_t loop = ~0u;
    const bool fine = xgmPicture(rom, a, end, [&](int order, const uint8_t* p, int count) {
      const int kind = order >> 4;
      if (kind == 1) for (int i = 0; i < count; ++i) put({0x50, p[i]});
      else if (kind == 2 || kind == 3) {
        for (int i = 0; i + 1 < count; i += 2) if (kind == 3 || (p[i] != 0x2A && p[i] != 0x2B)) put({kind == 2 ? 0x52 : 0x53, p[i], p[i + 1]});
      } else if (kind == 4) for (int i = 0; i < count; ++i) put({0x52, 0x28, p[i]});
      else if (kind == 5) {
        Voice& v = voices[order & 3];
        const int urgent = order >> 2 & 3, id = p[0];
        if (!id) v = Voice();
        else if (id < 64 && (v.from >= v.to || urgent >= v.urgent)) {
          const uint8_t* e = rom.data() + x.at + 4 * (id - 1);
          const uint32_t where = uint32_t(e[0] | e[1] << 8), size = uint32_t(e[2] | e[3] << 8);
          v = Voice();
          if (where != 0xFFFF && (where + size) << 8 <= x.samples) v.from = x.at + 0x100 + (where << 8), v.to = v.from + (size << 8), v.urgent = urgent;
        }
      }
    }, more, over, loop);
    if (!fine) break;
    fresh = !more;
    if (more) continue;
    ++n;
    const int64_t until = now + picture;
    const bool speaks = std::any_of(std::begin(voices), std::end(voices), [](const Voice& v) { return v.from < v.to; });
    if (speaks != speaking) speaking = speaks, put({0x52, 0x2B, speaks ? 0x80 : 0});
    if (speaks) {
      while (int64_t(std::ceil(double(tick) * kStep)) < now) ++tick;
      int64_t next = int64_t(std::ceil(double(tick) * kStep));
      if (next > now) wait(std::min(next, until) - now), now = std::min(next, until);
      while (now < until) {
        int sum = 0;
        for (Voice& v : voices) if (v.from < v.to) sum += int8_t(rom[v.from++]);
        dac.push_back(uint8_t(std::clamp(sum, -128, 127) + 128));
        next = std::min<int64_t>(int64_t(std::ceil(double(++tick) * kStep)), until);
        put({int(0x80 + (next - now))});
        now = next;
      }
    } else {
      wait(picture), now = until;
    }
  }
  put({0x66});
  out.assign(0x40, 0);
  auto set = [&](size_t where, uint32_t v) { for (int i = 0; i < 4; ++i) out[where + size_t(i)] = uint8_t(v >> (8 * i)); };
  for (const int b : {0x67, 0x66, 0x00}) out.push_back(uint8_t(b));
  for (int i = 0; i < 4; ++i) out.push_back(uint8_t(dac.size() >> (8 * i)));
  out.insert(out.end(), dac.begin(), dac.end());
  // (Everything still: the PSG's four voices, the six keys.)
  for (const int v : {0x9F, 0xBF, 0xDF, 0xFF}) out.push_back(0x50), out.push_back(uint8_t(v));
  for (const int c : {0, 1, 2, 4, 5, 6}) out.push_back(0x52), out.push_back(0x28), out.push_back(uint8_t(c));
  const size_t begin = out.size();
  out.insert(out.end(), notes.begin(), notes.end());
  std::memcpy(out.data(), "Vgm ", 4);
  set(0x04, uint32_t(out.size() - 4)), set(0x08, 0x150), set(0x0C, 3579545), set(0x18, uint32_t(now)), set(0x24, uint32_t(x.rate)), set(0x2C, 7670454), set(0x34, 0x0C);
  out[0x28] = 9, out[0x2A] = 16;
  if (x.back >= 0) set(0x1C, uint32_t(begin + loopAt - 0x1C)), set(0x20, uint32_t(now - int64_t(x.back) * picture));
  return out;
}
