// How Konami's Nintendo 64 driver tunes and fades its instruments, and what its drums are. Part of n64_music.cpp.
//
// The tables lie in the program itself; the banks' own keys, levels and envelopes are not looked at. An instrument has seven
// bytes: semitones, 64ths of one, attack, decay (rate and depth), fade, release, place. A drum has the instrument it is
// played with in front of them. The rates are places in a list of times, in ticks of 5 ms, that is read from its end.
// Note 60 plays a sample as fast as the driver's own output runs (the rate in the banks, 44,100); the semitones make up for the
// rate and the height it was recorded at: -5.6 for 32,000 Hz, -12 for 22,050; +42, +30, +18 and +6 for one instrument taken in
// four octaves. (Measured: each instrument of Castlevania's songs on its own against recordings of the game.)
struct KonamiTables {
  std::vector<size_t> instruments;  // a list for each of the first banks; the others play as they are
  size_t drums = 0, times = 0;      // times: the end of the list
  int drumCount = 0;
};

KonamiTables konamiTables(const N64Rom& rom) {
  KonamiTables t;
  const uint8_t* d = rom.at(0);
  const size_t size = rom.size(), most = std::min<size_t>(size, 0x400000) / 4;
  const uint32_t entry = be32(d + 8);
  auto word = [&](size_t i) { return be32(d + i * 4); };
  auto place = [&](uint32_t address) { return address >= entry && address - entry < size ? size_t(address - entry) + 0x1000 : size; };
  static const uint8_t kEnd[8] = {0x1D, 0xB0, 0x20, 0x08, 0x22, 0x60, 0x25, 0x80};  // 7600, 8200, 8800, 9600
  const uint8_t* end = std::search(d + 0x1000, d + most * 4, kEnd, kEnd + 8);
  if (end == d + most * 4) return t;
  t.times = size_t(end - d) + 8;
  auto looks = [&](size_t at) {  // twelve instruments that look like some
    int good = 0;
    for (size_t i = 0; i < 12 && at + 84 < size; ++i) good += d[at + i * 7 + 2] == 0x7F || d[at + i * 7 + 6] == 0x40;
    return good >= 8;
  };
  for (size_t i = 0x410; i + 6 < most; ++i) {
    const uint32_t w = word(i);
    if (t.instruments.empty() && w >> 26 == 35 && (w >> 21 & 31) == (w >> 16 & 31)) {
      // The list of an instrument's bank: lw a, x(a), then the instrument's number by 8, less itself.
      const uint32_t r = w >> 21 & 31;
      size_t k = 0;
      for (size_t j = i + 1; j < i + 4 && !k; ++j) if (word(j) >> 26 == 0 && (word(j) & 63) == 0 && (word(j) >> 6 & 31) == 3) k = j;
      if (!k) continue;
      const uint32_t n = word(k) >> 11 & 31;
      bool less = false;
      for (size_t j = k + 1; j < k + 3; ++j) less = less || (word(j) >> 26 == 0 && (word(j) & 63) == 35 && (word(j) >> 21 & 31) == n && (word(j) >> 11 & 31) == n);
      if (!less) continue;
      uint32_t banks = 0, high = 0;
      for (size_t j = i; j-- > i - 12;) {
        if (!high && word(j) >> 26 == 15 && (word(j) >> 16 & 31) == r) high = word(j) << 16;
        if (!banks && (word(j) >> 26 == 10 || word(j) >> 26 == 11)) banks = word(j) & 0xFFFF;
      }
      if (high < 0x80000000u || banks < 1 || banks > 16) continue;
      const size_t list = place(high + uint32_t(int32_t(int16_t(w))));
      if (list + banks * 4 > size) continue;
      std::vector<size_t> found;
      for (uint32_t b = 0; b < banks; ++b) {
        const size_t at = place(be32(d + list + b * 4));
        if (!looks(at)) break;
        found.push_back(at);
      }
      t.instruments = std::move(found);
    } else if (!t.drums && w >> 26 == 9 && (w & 0xFFFF) == 0xFDC0) {  // the note's number less 72, by 8
      uint32_t high = 0, r = 0;
      for (size_t j = i - 8; j < i + 6; ++j) {
        const uint32_t x = word(j);
        if (x >> 26 == 15 && (x & 0xFFFF) >= 0x8000 && (x & 0xFFFF) <= 0x8080) high = x << 16, r = x >> 16 & 31;
        else if (high && x >> 26 == 9 && (x >> 21 & 31) == r && (x >> 16 & 31) == r) {
          const size_t at = place(high + uint32_t(int32_t(int16_t(x))));
          if (at + 8 < size && d[at + 3] == 0x7F && d[at + 7] < 0x80) t.drums = at;
          break;
        }
      }
    }
  }
  while (t.drums && t.drumCount < 64 && t.drums + size_t(t.drumCount) * 8 + 8 <= size) {
    const uint8_t* e = d + t.drums + size_t(t.drumCount) * 8;
    if (e[3] != 0x7F || e[7] >= 0x80 || std::abs(int(int8_t(e[1]))) > 60) break;
    ++t.drumCount;
  }
  return t;
}

// The seven bytes put into a sound.
void konamiTune(Sound& s, const uint8_t* e, const uint8_t* times) {
  auto time = [&](int at) { return int32_t(u16(times - 2 - std::clamp(at, 0, 127) * 2)) * 5000; };
  s.keyBase = 60 - int8_t(e[0]), s.detune = int(std::lround(int8_t(e[1]) * 100 / 64.0));
  s.keyMin = s.velocityMin = 0, s.keyMax = s.velocityMax = 127, s.volume = 127;
  s.attack = time(e[2] & 127), s.attackLevel = 127;
  const int deep = e[3] & 15;
  const int32_t down = deep ? time(66 + (e[3] >> 4) * 4) : 0;
  if (e[4]) s.decay = down + time(e[4] & 127) + 5000, s.decayLevel = 0;
  else if (deep) s.decay = down, s.decayLevel = int(std::lround(127 * std::sqrt((256 - deep * 4) / 256.0)));
  else s.decay = -1, s.decayLevel = 127;
  s.release = time(2 + (e[5] & 31) * 4);
  s.pan = e[6] & 127;
}

// An instrument (below 1000) or a drum (from 1000 on) of a bank as the driver plays it: its sound, or false when there is none.
bool konamiSound(const N64Rom& rom, const KonamiTables& tables, const Bank& k, int bank, int number, Sound& sound) {
  static const uint8_t kPlain[7] = {0, 0, 0x7F, 0, 0, 0x1F, 0x40};
  const uint8_t* d = rom.at(0);
  const uint8_t* e = kPlain;
  if (number >= 1000) {
    if (number - 1000 >= tables.drumCount) return false;
    e = d + tables.drums + size_t(number - 1000) * 8, number = *e++;
  } else if (size_t(bank) < tables.instruments.size()) {
    e = d + tables.instruments[size_t(bank)] + size_t(number) * 7;
    if (e + 7 > d + rom.size()) return false;
  }
  if (size_t(number) >= k.instruments.size() || k.instruments[size_t(number)].sounds.empty()) return false;
  const int si = k.instruments[size_t(number)].sounds[0];  // (only the first is ever played)
  if (si < 0 || size_t(si) >= k.sounds.size()) return false;
  sound = k.sounds[size_t(si)];
  if (sound.wave < 0 || size_t(sound.wave) >= k.waves.size()) return false;
  konamiTune(sound, e, d + tables.times);
  return true;
}
