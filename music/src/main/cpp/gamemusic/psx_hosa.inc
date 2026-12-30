// The songs of Threads of Fate (Square, 1999). A pack ("BGMPACK ") holds the instruments ("HOSAWAH": for each how many
// tones, 16 bytes a tone) and the song ("HOSAV": up to 24 tracks of orders, 48 ticks to a quarter); the sounds are the file
// right before the pack on the disc. How the parts of a pack are laid out was learned from VGMTrans (zlib licence, see
// CREDITS); what every order does, how loudness, place and pitch are reckoned and how the song goes round was read from the
// game's own program. Included by ps2_music.cpp.

namespace {
struct HosaPack { size_t set = 16, song = 0; uint32_t count = 0; };
bool hosaHead(const std::vector<uint8_t>& d, HosaPack& h) {
  if (d.size() < 0x90 || std::memcmp(d.data(), "BGMPACK ", 8) != 0 || std::memcmp(&d[16], "HOSAWAH", 8) != 0) return false;
  h.song = u32(d, 8), h.count = u32(d, 24);
  return h.song >= 0x40 && h.song + 0x52 <= d.size() && std::memcmp(&d[h.song], "HOSAV", 5) == 0 && h.count >= 1 && h.count <= 128 && 28 + size_t(h.count) * 4 <= h.song &&
         d[h.song + 6] >= 1 && d[h.song + 6] <= 24;
}
} // namespace

// Where each of its sounds begins in the file before it (empty: no such pack).
std::vector<uint32_t> hosaSounds(const std::vector<uint8_t>& d) {
  std::vector<uint32_t> out;
  HosaPack h;
  if (!hosaHead(d, h)) return out;
  for (uint32_t i = 0; i < h.count; ++i) {
    const size_t at = h.set + u32(d, 28 + size_t(i) * 4);
    if (at + 4 > h.song) return {};
    const uint32_t tones = u32(d, at);
    if (tones > 128 || at + 4 + size_t(tones) * 16 > h.song) return {};
    for (uint32_t t = 0; t < tones; ++t) out.push_back(u32(d, at + 4 + size_t(t) * 16));
  }
  std::sort(out.begin(), out.end());
  out.erase(std::unique(out.begin(), out.end()), out.end());
  return out;
}

// `used`: how long the pack is.
std::shared_ptr<Ps2Score> hosaScore(const std::vector<uint8_t>& d, std::vector<uint8_t> body, size_t* used) {
  HosaPack h;
  if (!hosaHead(d, h) || hosaSounds(d).empty()) return nullptr;
  auto score = std::make_shared<Ps2Score>();
  Ps2Score& s = *score;
  s.body = std::move(body);
  s.instruments.assign(256, {});
  for (uint32_t i = 0; i < h.count; ++i) {
    size_t at = h.set + u32(d, 28 + size_t(i) * 4);
    const uint32_t tones = u32(d, at);
    int low = 0;
    for (at += 4; at < h.song && s.instruments[i].size() < tones; at += 16) {
      const uint8_t* r = &d[at];
      Tone t;
      t.sound = u32(d, at), t.volume = r[4] / 127.f;
      t.keyLow = low, t.keyHigh = r[5], low = std::max(low, r[5] + 1);
      t.root = 120 - r[6] - r[7] / 256.0 - 12 * std::log2(44100.0 / kRate);
      const uint32_t e = u32(d, at + 12);
      const int sustain = r[8] >> 4, release = r[8] & 15, attack = r[9] & 15;  // (the library's numbers: 1 up, 3 down, 5 up and 7 down in a curve)
      t.adsr1 = uint16_t((attack == 5 ? 0x8000 : 0) | (e >> 20 & 127) << 8 | (e >> 16 & 15) << 4 | (e & 15));
      t.adsr2 = uint16_t((sustain == 1 ? 0 : sustain == 5 ? 0x8000 : sustain == 7 ? 0xC000 : 0x4000) | (e >> 9 & 127) << 6 | (release == 7 ? 0x20 : 0) | (e >> 4 & 31));
      t.echo = r[10] ? 2 : 0;
      if (r[11] & 128) t.placed = true, t.pan = r[11] & 127;
      s.instruments[i].push_back(t);
    }
  }
  const size_t song = h.song;
  const int tracks = d[song + 6];
  s.law = 'o', s.chip = 44100, s.division = 48, s.channels = tracks;
  s.echoKind = std::min<int>(d[song + 7], 9), s.echoDepth = std::clamp(u16(d, song + 8) * 127 / 32767, 0, 127);
  s.volume = (u16(d, song + 12) + u16(d, song + 14)) / 2.0 / 16383;
  uint16_t lengths[32];
  for (size_t i = 0; i < 32; ++i) lengths[i] = u16(d, song + 16 + i * 2);

  size_t last = song + 0x50 + size_t(tracks) * 2;
  int64_t end = 0;
  int notes = 0;
  struct Slow { int64_t tick; int deep, every; };
  for (int n = 0; n < tracks; ++n) {
    size_t p = song + u16(d, song + 0x50 + size_t(n) * 2);
    int64_t tick = 0;
    int wait = 0, again = 0, length = 0, key = 60, strength = 100, slide = 0;
    bool over = false;
    int64_t offAt = -1;
    int offKey = 0;
    std::vector<Slow> sways;
    std::vector<std::pair<int64_t, int>> places{{0, 64}};
    const auto put = [&](Event::Kind kind, double value, int64_t at, int a = 0, int b = 0, uint32_t slow = 0) {
      Event e;
      e.tick = uint32_t(at), e.kind = kind, e.channel = uint8_t(n), e.a = uint8_t(a), e.b = uint8_t(b), e.value = value, e.over = slow;
      s.events.push_back(e);
    };
    const auto next = [&]() -> int { return p < d.size() ? d[p++] : (over = true, 0); };
    const auto number = [&] {
      const int a = next();
      return a & 128 ? (a & 127) << 7 | (next() & 127) : a;
    };
    const auto let = [&] { if (offAt >= 0) put(Event::Off, 0, offAt, offKey), offAt = -1; };
    const auto play = [&] {
      // (While it slides, a note that follows right on the one before goes on with its sound.)
      if (slide && offAt == tick) put(Event::Glide, offKey - key, tick, 0, 0, uint32_t(slide)), put(Event::Tie, 0, tick, key, strength), offAt = -1;
      else let(), put(Event::Note, 0, tick, key, strength);
      ++notes;
      if (slide) offAt = tick + length, offKey = key;
      else put(Event::Off, 0, tick + std::max(length, 1), key);
    };
    put(Event::Volume, 127, 0), put(Event::Expression, 127, 0), put(Event::Pan, 64, 0), put(Event::BendRange, 12, 0);
    if (!n) put(Event::Tempo, 114, 0);
    for (size_t most = 200000; most > 0 && !over; --most) {
      const int order = next(), low = order & 31, how = order >> 5 & 3;
      const int64_t now = tick;
      if (order < 128) {
        const int k = next();
        key = k & 127;
        if (how == 2) wait = again = number();
        else if (how == 3) wait = again = lengths[next() & 31];
        length = low == 31 ? number() : lengths[low];
        if (how == 1) wait = again = length;
        if (k & 128) strength = next() & 127;
        play();
      } else if (how == 1) {
        key = std::clamp(key + (order & 16 ? order & 15 : -(order & 15)), 0, 127);
        play();
        wait = again;
      } else {
        bool round = false;
        switch (low) {
          case 0: over = true; break;
          case 1: if (const int v = next()) put(Event::Tempo, v, now); break;
          case 2: case 13: case 21: next(); break;  // (the measure, which voices give way)
          case 3: put(Event::Program, next(), now), put(Event::Shape, 0, now, 0, 255); break;
          case 4: put(Event::Volume, next(), now); break;
          case 5: places.push_back({now, next()}), put(Event::Pan, places.back().second, now); break;
          case 6: put(Event::Expression, next(), now); break;
          case 7: { const int deep = next(), every = next(); sways.push_back({now, deep, std::max(every, 1)}); break; }
          case 8: next(), next(), next(), next(); break;  // (a vibrato: none of its songs has one)
          case 9: {
            const int begins = next();
            if (begins) round = true;
            else if (s.loopStart >= 0) { if (s.loopEnd < 0) s.loopEnd = tick; over = true; }
            break;
          }
          case 10: { const int a = next(), b = next(); put(Event::Bend, (a + b * 128 - 8192) / 8192.0, now); break; }
          case 14: slide = next(); break;
          case 15: let(), slide = 0; break;
          case 16: put(Event::Shape, next(), now, 0, 0); break;
          case 17: put(Event::Shape, next(), now, 0, 1); break;
          case 18: put(Event::Shape, next(), now, 0, 3); break;
          case 19: put(Event::Shape, next(), now, 0, 2); break;
          case 20: put(Event::Shape, next(), now, 0, 4); break;
          default: break;
        }
        if (over) break;
        if (how == 2) wait = number();
        else if (how == 3) wait = lengths[next() & 31];
        if (round && s.loopStart < 0) s.loopStart = now;
      }
      tick += wait;
      if (tick > 2000000) return nullptr;
    }
    let();
    last = std::max(last, p), end = std::max(end, tick);
    // The place wavers: so many ticks up, twice as many down, up again; half as far as it says.
    if (!sways.empty()) {
      size_t w = 0, at = 0;
      int stage = 0, count = 0, value = 0, step = 0, every = 1, said = -1;
      for (int64_t t = sways[0].tick; t <= tick; ++t) {
        while (at + 1 < places.size() && places[at + 1].first <= t) ++at, said = -1;
        for (; w < sways.size() && sways[w].tick <= t; ++w) {
          value = 0, stage = sways[w].deep ? 1 : 0, every = count = sways[w].every, step = sways[w].deep * 128 / every;
        }
        if (stage) {
          value += stage == 1 || stage == 4 ? step : -step;
          if (--count <= 0) stage = stage == 4 ? 1 : stage + 1, count = every;
        }
        const int place = std::clamp(places[at].second + (value >> 8), 0, 127);
        if (place != said) put(Event::Pan, place, t), said = place;
      }
    }
  }
  if (used) *used = last;
  if (notes < 2) return nullptr;
  if (s.loopEnd <= s.loopStart) s.loopStart = s.loopEnd = -1;
  if (s.loopEnd >= 0) {
    // (When it goes round every key is let go.)
    std::erase_if(s.events, [&](const Event& e) { return int64_t(e.tick) >= s.loopEnd && e.kind != Event::Off; });
    for (Event& e : s.events) if (int64_t(e.tick) > s.loopEnd) e.tick = uint32_t(s.loopEnd);
    end = s.loopEnd;
  }
  s.end = end;
  s.finish();
  return score;
}
