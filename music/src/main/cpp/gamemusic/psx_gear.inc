// Metal Gear Solid's songs. A stage's archive holds a file of songs (up to 24 tracks of orders, four bytes each, the last
// byte first) and tables of sounds (16 bytes each: where, key, fine tuning, envelope, place, how much softer) with the
// sounds behind them; one table of 103 sounds is there for the whole game. What every order does, how loudness and pitch are
// reckoned and how often the driver steps was read from the game's own program. Included by ps2_music.cpp.
//
// The driver wakes whenever an empty sound of 896 samples has gone round (49.2 times a second); a track's tick has passed
// when its tempo, added up, reaches 256.

namespace {
constexpr double kGearWakes = 44100.0 / 896;
constexpr uint8_t kGearPan[41] = {0, 2, 4, 7, 10, 13, 16, 20, 24, 28, 32, 36, 40, 45, 50, 55, 60, 65, 70, 75, 80, 84, 88, 92, 96, 100, 104, 107, 110, 112, 114, 116, 118, 120, 122, 123, 124, 125, 126, 127, 127};
double gearPan(double at) {
  at = std::clamp(at, 0.0, 40.0);
  const int i = std::min(int(at), 39);
  return kGearPan[i] + (kGearPan[i + 1] - kGearPan[i]) * (at - i);
}
} // namespace

// Where a table's sounds are listed: the number of the first, how many, and where the sounds' bytes go and lie.
bool gearTable(const std::vector<uint8_t>& d, GearTable& t) {
  if (d.size() < 64) return false;
  const uint32_t first = big(d, 0, 4), size = big(d, 4, 4);
  if (first & 15 || size & 15 || size < 16 || first > 0x1000 || size > 0x1000 || first + size > 0x1000 || 16 + size + 16 > d.size()) return false;
  t.first = int(first / 16), t.count = int(size / 16);
  t.address = big(d, 16 + size, 4), t.size = big(d, 20 + size, 4), t.at = 32 + size;
  return t.address < 0x80000 && t.size > 0 && t.size <= 0x80000 - t.address && t.at + t.size <= d.size();
}

int gearSongs(const std::vector<uint8_t>& d) {
  const uint32_t count = d.size() > 64 ? u32(d, 0) : 0;
  if (count < 1 || count > 15) return 0;
  for (uint32_t i = 1; i <= count; ++i) {
    const size_t at = u32(d, i * 4);
    if (at < 4 + count * 4 || at + 13 * 4 > d.size()) return 0;
    for (int t = 0; t < 13; ++t) if (const size_t track = u32(d, at + size_t(t) * 4); track & 3 || track + 4 > d.size()) return 0;
  }
  return int(count);
}

std::shared_ptr<Ps2Score> gearScore(const std::vector<uint8_t>& d, int index, const std::vector<std::vector<uint8_t>>& tables) {
  if (index < 0 || index >= gearSongs(d)) return nullptr;
  auto score = std::make_shared<Ps2Score>();
  Ps2Score& s = *score;
  s.instruments.assign(256, {});
  s.body.assign(0x80000, 0);
  std::array<int, 256> places;
  places.fill(10);
  for (const auto& table : tables) {
    GearTable t;
    if (!gearTable(table, t)) continue;
    std::memcpy(&s.body[t.address], &table[t.at], t.size);
    for (int i = 0; i < t.count && t.first + i < 256; ++i) {
      const uint8_t* w = &table[16 + size_t(i) * 16];
      Tone tone;
      tone.sound = uint32_t(w[0] | w[1] << 8 | w[2] << 16);
      // (Its table of pitches has 44100 between the keys 47 and 48.)
      tone.root = 47.2151 - int8_t(w[4]) - int8_t(w[5]) / 256.0 - 12 * std::log2(44100.0 / kRate);
      const int sustain = w[9] == 0 ? 1 : w[9] == 1 ? 3 : w[9] == 2 ? 0 : 2;
      tone.adsr1 = uint16_t((w[6] ? 0x8000 : 0) | (~w[7] & 127) << 8 | (~w[8] & 15) << 4 | (w[11] & 15));
      tone.adsr2 = uint16_t(sustain << 14 | (~w[10] & 127) << 6 | (w[12] ? 0x20 : 0) | (~w[13] & 31));
      tone.volume = 1, tone.pan = w[15];  // (how much softer it is than the others)
      if (tone.sound < 0x80000 - 32) s.instruments[size_t(t.first + i)] = {tone}, places[size_t(t.first + i)] = w[14] * 2;
    }
  }
  s.law = 'm', s.chip = 44100, s.division = 24, s.echoKind = 4, s.echoDepth = 64, s.channels = 13;

  const uint32_t list = u32(d, 4 + size_t(index) * 4);
  struct Round { int64_t from = -1, to = -1; };
  std::array<Round, 13> rounds{};
  int64_t from = -1, long_ = 0;
  uint32_t end = 0;
  int notes = 0, leader = -1;
  for (int pass = 0; pass < 2; ++pass) {
    for (int n = 0; n < 13; ++n) {
      size_t p = u32(d, list + size_t(n) * 4);
      if (!pass && leader < 0 && d[p + 3]) leader = n;
      uint32_t tick = 0;
      int voice = -1, trans = 0, detune = 0, tempo = 255, before = -1, stage = 0;
      bool ownPlace = false, sounding = false, over = false;
      double pitch = 0;
      struct Loop { size_t at = 0; int count = 0, volume = 0, tune = 0; int64_t tick = -1; } one, two;
      size_t home = 0, bracket = 0, after = 0;
      int64_t homeTick = -1;
      int slide = 0, slideFrom = 0, follow = 0;
      const auto put = [&](Event::Kind kind, double value, int a = 0, int b = 0, uint32_t slow = 0, uint32_t later = 0) {
        if (!pass) return;
        Event e;
        e.tick = tick + later, e.kind = kind, e.channel = uint8_t(n), e.a = uint8_t(a), e.b = uint8_t(b), e.value = value, e.over = slow;
        s.events.push_back(e);
      };
      const auto shape = [&](int which, int value) { put(Event::Shape, value, 0, which); };
      const auto take = [&](int number) {  // another sound: its own envelope and place
        voice = number & 255;
        put(Event::Program, voice);
        for (int i = 0; i < 8; ++i) shape(i, -1);
        if (!ownPlace) put(Event::Pan, places[size_t(voice)]);
      };
      put(Event::Volume, 0), put(Event::Pan, 10), put(Event::Echo, 1);
      for (size_t most = 300000; most > 0 && !over && p + 4 <= d.size(); --most) {
        if (pass && from >= 0 && rounds[size_t(n)].from >= 0 && int64_t(tick) >= from + long_) break;
        const int order = d[p + 3], x = d[p + 2], y = d[p + 1], z = d[p];
        p += 4;
        const auto round = [&](size_t to, int64_t since) {  // for ever: the song's own loop
          if (!pass) rounds[size_t(n)] = {since, tick}, over = true;
          else p = to;
        };
        if (order == 0 || order == 0xFF) break;
        if (order < 128) {
          int key = order;
          if (order >= 0x48) take(order + 184), key = 0x24;
          int at = (key + trans) * 256 + detune + one.tune + two.tune;
          at = ((at % 24576) + 24576) % 24576;
          const int strength = std::clamp((z & 127) + one.volume + two.volume, 0, 127);
          const double now = at / 256.0;
          put(Event::Fine, now - std::floor(now));
          const bool keyed = !sounding && z;
          if (keyed) {
            if (slide && slideFrom) put(Event::Glide, slideFrom >= 0x7F ? 256 - slideFrom : -slideFrom, 0, 0, uint32_t(slide));
            else if (follow && before >= 0) put(Event::Glide, pitch - now, 0, 0, uint32_t(std::max(1.0, 384.0 / follow * tempo / 256)));
            else put(Event::Glide, 0);
            put(Event::Note, 0, int(now), strength), ++notes;
          } else {
            put(Event::Tie, 0, int(now), strength);
          }
          pitch = now, before = order;
          if (p + 4 <= d.size() && d[p + 3] == 0xE4) {  // on to another key, in so many ticks, after so many
            const double to = d[p] + trans + detune / 256.0;
            if (d[p + 1]) put(Event::Lean, to - now, 0, 0, d[p + 1], d[p + 2]);
            p += 4;
          }
          const int gate = std::max(1, x * y / 100);
          sounding = y >= 100;
          if (!sounding) put(Event::Off, 0, int(now), 0, 0, uint32_t(std::min(gate, x)));
          tick += uint32_t(x);
          continue;
        }
        switch (order) {
          case 0xD0: tempo = x; if (n == leader && x) put(Event::Tempo, kGearWakes * x / 256 / 24 * 60); break;
          case 0xD1: tempo = y; if (n == leader && y) put(Event::Tempo, kGearWakes * y / 256 / 24 * 60, 0, 0, 0, uint32_t(x)); break;
          case 0xD2: case 0xD3: case 0xD4: put(Event::Off, 0, int(pitch)), sounding = false, take(x); break;
          case 0xD5: put(Event::Volume, x); break;
          case 0xD6: put(Event::Volume, y, 0, 0, uint32_t(x)); break;
          case 0xD7: shape(0, ~x & 127), shape(1, ~y & 15), shape(2, z & 15), shape(5, 0); break;
          case 0xD8: shape(3, ~x & 127), shape(6, 2); break;
          case 0xD9: shape(4, ~x & 31), shape(7, 0); break;
          case 0xDD: ownPlace = x != 0, put(Event::Pan, std::clamp(int8_t(y) + 20, 0, 40)); break;
          case 0xDE: put(Event::Pan, std::clamp(int8_t(y) + 20, 0, 40), 0, 0, uint32_t(x)); break;
          case 0xDF: trans = int8_t(x); break;
          case 0xE0: detune = int8_t(x) * 4; break;
          case 0xE1:
            // (A wave takes 64 steps; so many out of 256 are gone at each waking, eight times as many as it says.)
            put(Event::Sway, y * kGearWakes * 8 / 256 / 64 * 1000, std::min(255, int(x * 256.0 / std::max(tempo, 1) / kGearWakes * 50)));
            put(Event::SwayDepth, z < 128 ? z * 2 * 255 / 256 / 256.0 : ((z & 127) + 2) * 127 / 256.0);
            break;
          case 0xE5: slide = y, slideFrom = z, follow = 0; break;
          case 0xE6: follow = x, slide = 0; break;
          case 0xE7: one = {p, 0, 0, 0, tick}; break;
          case 0xE8: case 0xEA: {
            Loop& loop = order == 0xE8 ? one : two;
            if (!loop.at) break;
            if (!x) { round(loop.at, loop.tick); break; }
            if (++loop.count != x) loop.volume += int8_t(y), loop.tune += int8_t(z) * 8, p = loop.at;
            break;
          }
          case 0xE9: two = {p, 0, 0, 0, tick}; break;
          case 0xEB: home = p, homeTick = tick; break;
          case 0xEC: if (home) round(home, homeTick); else over = true; break;
          case 0xED: bracket = p, stage = 0; break;
          case 0xEE:
            if (stage == 0) stage = 1;
            else if (stage == 1) stage = 2, after = p, p = bracket;
            else stage = 1, p = after;
            break;
          case 0xF2: put(Event::Off, 0, int(pitch)), sounding = false, tick += uint32_t(x); break;
          case 0xF3: {
            const int gate = std::max(1, x * y / 100);
            sounding = y >= 100;
            if (!sounding) put(Event::Off, 0, int(pitch), 0, 0, uint32_t(std::min(gate, x)));
            tick += uint32_t(x);
            break;
          }
          default: break;
        }
      }
      if (!pass) {
        Round& r = rounds[size_t(n)];
        if (r.to <= r.from) r = {};
        end = std::max(end, tick);
        if (r.from >= 0) from = std::max(from, r.from), long_ = std::max(long_, r.to - r.from);
      }
    }
    if (!pass && notes < 0) return nullptr;
  }
  if (notes < 2) return nullptr;
  s.end = from >= 0 ? from + long_ : end, s.loopStart = from, s.loopEnd = from >= 0 ? from + long_ : -1;
  s.finish();
  return score;
}
