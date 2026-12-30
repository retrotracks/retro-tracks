// Naughty Dog's songs in Crash Team Racing. One file ("HOWL") has it all: a list of how long each of its sounds is, banks
// (a list of sounds, the sounds themselves a sector on) and song files: up to 255 long and short instruments (short ones: a
// sound for each key, for the drums), then a few songs of up to 24 tracks, orders with times in front as in a MIDI file.
// The layout is described by CTR-tools, how the driver reckons by CTR-ModSDK (see CREDITS). Included by ps2_music.cpp.
//
// The world map's song has twenty tracks of which each world plays its own: `index` is the song's number in its file, and from
// the fifth bit on which of its tracks play (none said: all).

bool howlHead(const std::vector<uint8_t>& d, HowlHead& h) {
  if (d.size() < 40 || std::memcmp(d.data(), "HOWL", 4) != 0 || u32(d, 8) || u32(d, 12)) return false;
  const uint32_t sounds = u32(d, 16), effects = u32(d, 20), engines = u32(d, 24), banks = u32(d, 28), songs = u32(d, 32);
  if (!sounds || sounds > 4000 || effects > 4000 || engines > 400 || !banks || banks > 1000 || !songs || songs > 400) return false;
  h.size = 40 + size_t(sounds) * 4 + size_t(effects + engines) * 8 + size_t(banks + songs) * 2;
  h.lengths.clear(), h.banks.clear(), h.songs.clear();
  if (d.size() < h.size) return true;  // (only how long it is)
  for (uint32_t i = 0; i < sounds; ++i) h.lengths.push_back(u32(d, 40 + size_t(i) * 4) >> 16 << 3);
  size_t p = 40 + size_t(sounds) * 4 + size_t(effects + engines) * 8;
  for (uint32_t i = 0; i < banks; ++i, p += 2) h.banks.push_back(uint32_t(u16(d, p)) << 11);
  for (uint32_t i = 0; i < songs; ++i, p += 2) h.songs.push_back(uint32_t(u16(d, p)) << 11);
  return true;
}

// The sounds of a bank, and how long it is with them.
std::vector<int> howlBank(const HowlHead& h, const std::vector<uint8_t>& d, uint32_t& size) {
  std::vector<int> out;
  size = 2048;
  const size_t count = d.size() >= 2 ? u16(d, 0) : 0;
  if (count > 1000 || 2 + count * 2 > d.size()) return out;
  for (size_t i = 0; i < count; ++i) {
    const int n = int(u16(d, 2 + i * 2));
    if (size_t(n) >= h.lengths.size()) return {};
    out.push_back(n), size += h.lengths[size_t(n)];
  }
  return out;
}

HowlSong howlSong(const std::vector<uint8_t>& d) {
  HowlSong s;
  if (d.size() < 12 || u32(d, 0) > d.size() || u32(d, 0) < 32) return s;
  const size_t longs = d[4], shorts = d[5], count = u16(d, 6), from = 8 + longs * 12 + shorts * 8;
  if (!count || count > 15 || from + count * 2 + 8 > d.size()) return s;
  const size_t start = (from + count * 2 + 3) & ~size_t(3);
  for (size_t i = 0; i < longs; ++i) s.sounds.push_back(int(u16(d, 8 + i * 12 + 6)));
  for (size_t i = 0; i < shorts; ++i) s.sounds.push_back(int(u16(d, 8 + longs * 12 + i * 8 + 4)));
  for (size_t i = 0; i < count; ++i) {
    const size_t at = start + u16(d, from + i * 2);
    if (at + 6 > d.size() || !d[at + 1] || d[at + 1] > 24 || !u16(d, at + 2) || !u16(d, at + 4)) return {};
    s.songs.push_back(at);
  }
  return s;
}

// `print`: the same for two songs that sound the same, though their instruments stand elsewhere in their lists.
std::shared_ptr<Ps2Score> howlScore(const std::vector<uint8_t>& head, const std::vector<uint8_t>& d, int index, const std::vector<std::vector<uint8_t>>& banks, uint64_t* print) {
  HowlHead h;
  const HowlSong song = howlSong(d);
  const size_t number = size_t(index & 15);
  if (!howlHead(head, h) || h.lengths.empty() || number >= song.songs.size()) return nullptr;
  auto score = std::make_shared<Ps2Score>();
  Ps2Score& s = *score;
  std::map<int, uint32_t> places;
  for (const auto& bank : banks) {
    uint32_t size = 0, at = 2048;
    for (const int n : howlBank(h, bank, size)) {
      const uint32_t long_ = h.lengths[size_t(n)];
      if (at + long_ <= bank.size() && !places.count(n)) places[n] = uint32_t(s.body.size()), s.body.insert(s.body.end(), bank.begin() + at, bank.begin() + at + long_), s.body.resize(s.body.size() + 32);
      at += long_;
    }
  }
  const auto rootOf = [](int key, uint32_t pitch) { return key - 12 * std::log2(std::max<uint32_t>(pitch, 1) / 4096.0 * 44100 / kRate); };
  const size_t longs = d[4], shorts = d[5];
  s.instruments.assign(256, {});
  for (size_t i = 0; i < longs; ++i) {
    const size_t p = 8 + i * 12;
    const auto at = places.find(int(u16(d, p + 6)));
    if (at == places.end()) continue;
    Tone t;
    t.sound = at->second, t.volume = d[p + 1] / 255.f, t.root = rootOf(60, u16(d, p + 4)), t.adsr1 = uint16_t(u16(d, p + 8)), t.adsr2 = uint16_t(u16(d, p + 10));
    s.instruments[i] = {t};
  }
  for (size_t i = 0; i < shorts && i < 128; ++i) {
    const size_t p = 8 + longs * 12 + i * 8;
    const auto at = places.find(int(u16(d, p + 4)));
    if (at == places.end()) continue;
    Tone t;
    t.sound = at->second, t.volume = d[p + 1] / 255.f, t.keyLow = t.keyHigh = int(i), t.root = rootOf(int(i), u16(d, p + 2)), t.adsr1 = 0x80FF, t.adsr2 = 0x1FC2;
    s.instruments[255].push_back(t);
  }
  const size_t at = song.songs[number], tracks = d[at + 1];
  const uint32_t beats = u16(d, at + 2), division = u16(d, at + 4);
  s.law = 'r', s.chip = 44100, s.channels = int(tracks), s.division = int(division), s.echoDepth = 0;
  const auto put = [&](size_t channel, int64_t tick, Event::Kind kind, double value, int a = 0, int b = 0) {
    Event e;
    e.tick = uint32_t(tick), e.kind = kind, e.channel = uint8_t(channel), e.a = uint8_t(a), e.b = uint8_t(b), e.value = value;
    s.events.push_back(e);
  };
  // (It counts so many ticks a second, whole ones.)
  put(0, 0, Event::Tempo, std::max(1u, beats * division / 60) * 60.0 / division);
  const size_t first = (at + 6 + tracks * 2 + 3) & ~size_t(3);
  uint64_t mark = 1469598103934665603u;
  const auto say = [&](uint64_t v) { mark = (mark ^ v) * 1099511628211u; };
  const int active = index >> 4;
  std::vector<int64_t> ends(tracks, 0);
  int64_t end = 0;
  int notes = 0;
  // Once for how long each track is, then every track over and over until the longest ends.
  for (int pass = 0; pass < 2; ++pass) {
    for (size_t t = 0; t < tracks; ++t) {
      if (active && !(active >> t & 1)) continue;
      const size_t from = first + u16(d, at + 6 + t * 2);
      if (from + 2 > d.size()) return nullptr;
      const bool drums = d[from] & 1;
      if (pass) put(t, 0, Event::Volume, 128), put(t, 0, Event::Expression, 128), put(t, 0, Event::Pan, 63.75), put(t, 0, Event::BendRange, 2), put(t, 0, Event::Program, drums ? 255 : 0);
      for (int64_t base = 0; !pass || base < end - end / 50; base += ends[t]) {
        int64_t tick = base;
        size_t p = from + 2;
        int program = 0;
        for (size_t most = 200000; most > 0 && p < d.size(); --most) {
          uint32_t wait = 0;
          for (int i = 0; i < 5 && p < d.size(); ++i) {
            const int c = d[p++];
            wait = wait << 7 | uint32_t(c & 127);
            if (!(c & 128)) break;
          }
          tick += wait;
          if (p + 3 > d.size()) break;
          const int order = d[p], x = d[p + 1], y = d[p + 2];
          if (order == 3 || order > 10) break;
          p += order == 5 ? 3 : order == 0 || order == 2 || order == 4 ? 1 : 2;
          if (!pass) {
            if (order == 9) program = x;
            if (order == 5) {
              ++notes;
              const size_t w = drums ? 8 + longs * 12 + size_t(x) * 8 : 8 + size_t(program) * 12;
              if (drums ? size_t(x) < shorts : size_t(program) < longs) say(uint64_t(tick) << 32 | uint32_t(y) << 24 | (drums ? 200u : uint32_t(x)) << 16 | u16(d, w + (drums ? 4 : 6)));
            }
            continue;
          }
          if (tick >= end && order != 1) continue;
          const int64_t now = std::min(tick, end);
          switch (order) {
            case 1: put(t, now, Event::Off, 0, x & 127); break;
            case 5: put(t, now, Event::Note, 0, x & 127, y & 127); break;
            case 6: put(t, now, Event::Volume, x * 128 / 255.0); break;
            case 7: put(t, now, Event::Pan, x * 127 / 255.0); break;
            case 9: if (!drums) put(t, now, Event::Program, x); break;
            case 10: put(t, now, Event::Bend, (x - 128) / 128.0); break;
            default: break;
          }
        }
        if (pass) continue;
        ends[t] = std::max<int64_t>(tick - base, 1), end = std::max(end, tick);
        break;
      }
    }
    if (!pass && (notes < 2 || end < 2 || end > 4000000)) return nullptr;
    if (!pass && s.events.size() > 4000000) return nullptr;
  }
  if (print) *print = mark;
  s.end = s.loopEnd = end, s.loopStart = 0;
  s.finish();
  return score;
}
