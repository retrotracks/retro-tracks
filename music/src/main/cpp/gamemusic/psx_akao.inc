// PlayStation 1 songs of Square's own ("AKAO"). Version 3: Final Fantasy VIII and IX, SaGa Frontier 2, Legend of Mana,
// Vagrant Story, Chocobo Racing, Front Mission 3. Version 1: Final Fantasy VII, SaGa Frontier. Version 2: Parasite Eve.
// A song has a track for each voice, a list of instruments (which sound
// for which keys) and a drum kit; the sounds lie in "AKAO" collections of their own, one that every song shares and one
// the song names. What is known of the format owes much to VGMTrans. Included by ps2_music.cpp.

constexpr size_t kEffects = 0x810;  // the head of a list of effects
int akaoKind(const std::vector<uint8_t>& d) {
  if (d.size() < 0x40 || std::memcmp(d.data(), "AKAO", 4) != 0) return 0;
  const auto zero = [&](size_t from, size_t to) { return std::all_of(d.begin() + std::ptrdiff_t(from), d.begin() + std::ptrdiff_t(to), [](uint8_t v) { return v == 0; }); };
  // Sounds: where they go in the chip's memory, their size, the first one's number, how many.
  const uint32_t place = u32(d, 0x10), size = u32(d, 0x14), first = u32(d, 0x18), count = u32(d, 0x1C);
  const bool sounds = u16(d, 6) == 0 && zero(0x20, 0x40) && place >= 0x1000 && place < 0x80000 && size >= 16 && size <= 0x80000 && !(size & 15) && first < 256;
  // (The older kind: 64 bytes to a sound, and places in the chip's memory. How many: up to the number said, or to 128.)
  if (sounds && d.size() >= 0x50 && u32(d, 0x40) >= place && u32(d, 0x40) < place + size && u32(d, 0x44) >= place && u32(d, 0x44) < place + size && (count > first || (count == 0 && first < 128)) && count <= 256) return 4;
  if (u16(d, 6) == 0 && zero(0x20, 0x40) && place >= 0x1000 && place < 0x80000 && size >= 16 && size <= 0x80000 && !(size & 15) && first < 256 && count >= 1 && count <= 256 && first + count <= 256) return 2;
  // A song: its size, its tracks, and behind them its instruments.
  const uint32_t tracks = u32(d, 0x20), split = u32(d, 0x30), drums = u32(d, 0x34);
  const uint32_t length = u16(d, 6);
  if (length >= 0x48 && tracks && zero(0x24, 0x30) && zero(0x38, 0x40) && (!split || 0x30 + split < length + 0x40u) && (!drums || 0x34 + drums < length + 0x40u)) return 1;
  // Older songs: the tracks' bits, one after another from the first, then where each begins (after 12 more bytes in version 2).
  const uint32_t voices = u32(d, 0x10);
  if (length >= 0x10 && voices && voices < 0x1000000 && !(voices & (voices + 1))) {
    int n = 0;
    while (voices >> n & 1) ++n;
    if (u16(d, 0x14) >= n * 2 - 2 && u16(d, 0x14) < length && (n < 2 || (u16(d, 0x16) > 0 && u16(d, 0x16) < length)) && (n < 3 || (u16(d, 0x18) > 0 && u16(d, 0x18) < length))) return 3;
    if (u16(d, 0x20) >= n * 2 - 2 && u16(d, 0x20) < n * 2 + 6 && u16(d, 0x14) == u16(d, 0x14) && (n < 2 || (u16(d, 0x22) > 0 && u16(d, 0x22) < length + 0x20))) return 5;
  }
  // The game's sound effects: no numbers in the head, then where the one or two voices of each begin, one after another.
  if (zero(4, 16)) {
    int there = 0, before = -2;
    for (size_t p = 0x10; p < 0x40; p += 2) {
      const int at = u16(d, p);
      if (at == 0xFFFF) continue;
      if (at < before + 2 || at > 4096 || (!there && at)) return 0;
      before = at, ++there;
    }
    if (there >= 12) return 6;
  }
  return 0;
}
// How long a list of effects is (0: it is none), by its whole head.
int64_t akaoEffects(const std::vector<uint8_t>& d) {
  if (d.size() < kEffects || akaoKind(d) != 6) return 0;
  int last = 0;
  for (size_t p = 0x10; p < 0x410; p += 2) if (const int at = u16(d, p); at != 0xFFFF) { if (at < last) return 0; last = at; }
  return int64_t(kEffects) + last + 1024;
}
int akaoCount(const std::vector<uint8_t>& d) { return int(u32(d, 0x1C) > u32(d, 0x18) ? u32(d, 0x1C) - u32(d, 0x18) : 128 - u32(d, 0x18)); }  // (of the older kind)
int64_t akaoSize(const std::vector<uint8_t>& d) {
  const int kind = akaoKind(d);
  if (kind == 3 || kind == 5) return int64_t(u16(d, 6)) + 0x10;
  if (kind == 4) return 0x40 + int64_t(akaoCount(d)) * 64 + u32(d, 0x14);
  return kind == 1 ? int64_t(u16(d, 6)) : kind == 2 ? 0x40 + int64_t(u32(d, 0x1C)) * 16 + u32(d, 0x14) : 0;
}
int akaoSounds(const std::vector<uint8_t>& song) { return u16(song, 0x14); }
int akaoNumber(const std::vector<uint8_t>& d) { return u16(d, 4); }
void akaoRange(const std::vector<uint8_t>& sounds, int& first, int& count) { first = int(u32(sounds, 0x18)), count = akaoKind(sounds) == 4 ? akaoCount(sounds) : int(u32(sounds, 0x1C)); }

namespace {

constexpr int kSplit = 256, kDrums = 256 + 16;  // instruments: the 256 sounds by their numbers, the song's own, its drums

struct AkaoSound {
  bool there = false;
  uint32_t sound = 0;
  double root = 60;
  uint16_t adsr1 = 0, adsr2 = 0;
};

void akaoTable(Ps2Score& score, const std::vector<uint8_t>& d, std::array<AkaoSound, 256>& table) {
  int first = 0, count = 0;
  akaoRange(d, first, count);
  const size_t sounds = 0x40 + size_t(count) * 16;
  const uint32_t base = uint32_t(score.body.size());
  if (sounds > d.size()) return;
  for (int i = 0; i < count && first + i < 256; ++i) {
    const size_t p = 0x40 + size_t(i) * 16;
    AkaoSound& s = table[size_t(first + i)];
    const uint32_t from = u32(d, p), loop = u32(d, p + 4);
    if (sounds + from + 16 > d.size()) continue;
    // How fast it plays at its own key: one and a fraction, or less than one.
    const int fine = int16_t(u16(d, p + 8));
    const double speed = fine >= 0 ? 1 + fine / 32768.0 : uint16_t(fine) / 65536.0;
    s.there = true, s.sound = base + from;
    s.root = int16_t(u16(d, p + 10)) - 12 * std::log2(std::max(speed, 1e-4)) - 12 * std::log2(44100.0 / kRate);
    s.adsr1 = u16(d, p + 12), s.adsr2 = u16(d, p + 14);
    if (loop >= from && loop < from + 0x80000) score.loops[s.sound] = loop - from;
  }
  score.body.insert(score.body.end(), d.begin() + std::ptrdiff_t(sounds), d.end());
}

// The older kind: where a sound lies in the chip's memory, its shape in eight bytes, and its speed at each of twelve keys.
void akaoOldTable(Ps2Score& score, const std::vector<uint8_t>& list, size_t at, int first, int count, const std::vector<uint8_t>& sounds, size_t from, uint32_t place, std::array<AkaoSound, 256>& table) {
  const uint32_t base = uint32_t(score.body.size());
  for (int i = 0; i < count && first + i < 256; ++i) {
    const size_t p = at + size_t(i) * 64;
    if (p + 64 > list.size()) break;
    const uint32_t sound = u32(list, p), loop = u32(list, p + 4), pitch = u32(list, p + 16);
    if (sound < place || from + (sound - place) + 16 > sounds.size() || pitch < 64 || pitch > 0x40000) continue;
    AkaoSound& s = table[size_t(first + i)];
    const uint8_t* b = &list[p + 8];
    s.there = true, s.sound = base + (sound - place);
    s.root = 72 - 12 * std::log2(pitch / 4096.0) - 12 * std::log2(44100.0 / kRate);
    s.adsr1 = uint16_t((b[5] >> 2 & 1) << 15 | (b[0] & 127) << 8 | (b[1] & 15) << 4 | (b[2] & 15));
    s.adsr2 = uint16_t((b[6] >> 1 & 3) << 14 | (b[3] & 127) << 6 | (b[7] >> 2 & 1) << 5 | (b[4] & 31));
    if (loop >= sound && loop < sound + 0x80000) score.loops[s.sound] = loop - sound;
  }
  if (from < sounds.size()) score.body.insert(score.body.end(), sounds.begin() + std::ptrdiff_t(from), sounds.end());
}

struct AkaoTrack {
  const std::vector<uint8_t>& d;
  Ps2Score* s;  // null: only how long it is
  int channel;
  size_t p;
  int64_t stop;  // no further than this
  uint32_t tick = 0;
  int64_t loopFrom = -1, loopTo = -1;
  int notes = 0, lastNote = 0;
  bool bad = false;
  int version = 3;
  double clock = 240;  // how often a second the driver counts (its timer: 17,640; in Final Fantasy VII 17,361)
  std::map<size_t, int>* kits = nullptr;  // older songs: a drum kit is told by its place; the number it gets here
  std::map<size_t, int>* splits = nullptr;  // version 2: instruments spread over the keys, told by their place too
  int why = 0;                            // what could not be read
  uint32_t wider = 0;                     // which of the wider orders it has
  // The game's sound effects a song sets off (Chrono Cross's "Life" has its bells so), as loud and where the track is then.
  struct Strike { uint32_t tick = 0; int effect = 0; double volume = 127, pan = 64; };
  std::vector<Strike>* strikes = nullptr;
  struct Now { double from = 0, to = 0; uint32_t since = 0, over = 0; double at(uint32_t t) const { return t >= since + over ? to : from + (to - from) * (t - since) / over; } };
  Now loud{127, 127}, side{64, 64};
  void sets(Now& what, double to, uint32_t over = 0) { what = {what.at(tick), to, tick, over}; }

  void put(Event::Kind kind, double value, uint32_t over = 0, int a = 0, int b = 0) {
    if (!s) return;
    Event e;
    e.tick = tick, e.kind = kind, e.channel = uint8_t(channel), e.a = uint8_t(a), e.b = uint8_t(b), e.value = value, e.over = over;
    s->events.push_back(e);
  }
  // How many bytes follow an event (-1: it ends the track, or is none).
  int after(int op, int more) const {
    if (version == 1 && op >= 0xE8) {
      static constexpr int8_t kOld[0x18] = {2, 3, 2, 3, 2, 0, 2, 3, 3, 3, 1, 1, 2, 0, 1, 2, 1, 0, 0, 0, 2, 2, 2, -1};
      return kOld[op - 0xE8];
    }
    static constexpr int8_t kBytes[0x50] = {-1, 1, 1, 1, 2, 1, 0, 0, 1, 2, 1, 2, 1, 1, 1, 1, 2, 1, 1, 0, 3, 1, 0, 1, 3, 1, 0, 1, 2, 1, 0, 1, 1, 1, 0, 0, 0, 0, 0, 0,
                                            0, 1, 0, 0, 0, 0, 1, 1, 0, 0, 1, 1, 0, 0, 0, 0, 1, 1, 1, 0, 1, 2, 2, 2, 1, 1, 1, -1, 2, 2, 2, -1, -1, -1, -1, -1, -1, -1, -1, -1};
    static constexpr int8_t kMore[0x20] = {2, 3, 2, 3, 0, 0, 2, 3, 3, 3, 1, 1, 0, 0, 2, 0, 1, 0, 2, 0, 1, 2, 2, -1, -1, 3, 0, 0, 1, 0, 0, 0};
    if (op == (version == 2 ? 0xFC : 0xFE)) return more < 0x20 && kMore[more] >= 0 ? kMore[more] + (version == 2 && more == 4 ? 3 : version == 2 && (more == 0x0B || more == 0x14) ? 2 : 1) : -1;
    return op >= 0xA0 && op < 0xF0 ? kBytes[op - 0xA0] : -1;
  }
  // Is the next thing to sound a tie? (What stands before it, a change of loudness say, does not end the note.)
  struct Layer { size_t at = 0; int count = 0; uint32_t tick = 0; };
  bool tied(size_t at, std::vector<Layer> layers) const {
    for (int steps = 0; steps < 64 && at + 2 < d.size(); ++steps) {
      const int op = d[at];
      if (op <= 0x99) return op / 11 == 12;
      if (version == 3 && op >= 0xF0 && op <= 0xFD) return op == 0xFC;
      if (op == 0xC8) layers.push_back({at + 1, 0, 0});
      if (op == 0xC9 && !layers.empty()) {
        if (++layers.back().count < (d[at + 1] ? d[at + 1] : 256)) { at = layers.back().at; continue; }
        layers.pop_back();
      }
      if (op == 0xCA) { if (layers.empty()) return false; at = layers.back().at; continue; }
      if (op == (version == 2 ? 0xFC : 0xFE) && version > 1 && d[at + 1] == 6) { at = size_t(std::max<int64_t>(0, int64_t(at) + (version == 2 ? 4 : 2) + int16_t(u16(d, at + 2)))); continue; }
      if (version == 1 && op == 0xEE) { at = size_t(std::max<int64_t>(0, int64_t(at) + 3 + int16_t(u16(d, at + 1)))); continue; }
      const int more = after(op, d[at + 1]);
      if (more < 0) return false;
      at += size_t(more) + 1;
    }
    return false;
  }
  bool gone = false;  // the track has been all round
  // The orders every version has, under other numbers: speed, echo, drums, jumps.
  template <class Byte, class Jump>
  void wide(int what, const Byte& byte, const Jump& jump, bool& drums, std::vector<Layer>& layers, std::map<size_t, uint32_t>& passed, std::vector<size_t>&) {
    switch (what) {
      case 0: { const int v = u16(d, p); p += 2; put(Event::Tempo, v / 65536.0 * clock / 48 * 60); break; }
      case 1: { int over = byte(); if (!over) over = 256; const int v = u16(d, p); p += 2; put(Event::Tempo, v / 65536.0 * clock / 48 * 60, uint32_t(over)); break; }
      case 2: { const int v = int16_t(u16(d, p)); p += 2; put(Event::Depth, std::clamp(v / 32768.0 * 127, 0.0, 127.0)); break; }
      case 3: { byte(); const int v = int16_t(u16(d, p)); p += 2; put(Event::Depth, std::clamp(v / 32768.0 * 127, 0.0, 127.0)); break; }
      case 4:
        drums = true;
        if (version == 3) put(Event::Program, kDrums);
        else if (const size_t at = jump(); kits && (kits->size() < 100 || kits->count(at))) put(Event::Program, kDrums + 1 + kits->emplace(at, int(kits->size())).first->second);
        put(Event::Shape, -1, 0, 0, 255);
        break;
      case 5: drums = false; break;
      case 6: {
        const size_t to = jump();
        const auto been = passed.find(to);
        if (been != passed.end() && to < p) {
          if (tick <= been->second && loopTo < 0) { bad = true, why = 6; break; }
          if (loopTo < 0) loopFrom = been->second, loopTo = tick;
          if (!s) { gone = true; return; }
        }
        p = to;
        break;
      }
      case 7: byte(), jump(); break;  // (what the game asks for: the usual way goes on)
      default: {
        const int times = byte();
        const size_t to = jump();
        if (layers.empty() || layers.back().count + 1 != times) break;
        if (what == 9) layers.pop_back();
        p = to;
      }
    }
  }
  void run() {
    static constexpr uint8_t kLong[11] = {0xC0, 0x60, 0x30, 0x18, 0x0C, 0x06, 0x03, 0x20, 0x10, 0x08, 0x04};
    std::vector<Layer> layers;
    std::map<size_t, uint32_t> passed;  // where the track has been, for the jump that goes back
    std::vector<size_t> calls;
    int octave = 4, transpose = 0, once = 0, fixed = 0, last = 0, key = -1, glide = 0;
    double tune = 0;
    bool slur = false, full = false, drums = false, sounding = false;
    const auto byte = [&]() -> int { return p < d.size() ? d[p++] : (bad = true, 0); };
    const auto jump = [&]() { const size_t here = p; const int by = int16_t(u16(d, p)); p += 2; return size_t(std::max<int64_t>(0, int64_t(here) + by + (version < 3 ? 2 : 0))); };
    const auto tuned = [&] { put(Event::Fine, tune); };
    // (Beyond the right end is still the right end.)
    const auto place = [&](int v) { return version == 3 ? std::min(v, 127) : v & 127; };
    // (Up to twice as loud: no song asks for it, the effects do.)
    const auto much = [&](int v) { return version == 3 ? v : v & 127; };
    for (int most = 400000; most > 0 && !bad && int64_t(tick) < stop; --most) {
      if (p >= d.size()) { bad = true; break; }
      passed.emplace(p, tick);
      const int op = d[p++];
      if (op <= 0x99 || (version == 3 && op >= 0xF0 && op <= 0xFD)) {
        const int which = op <= 0x99 ? op / 11 : op - 0xF0;
        int wait = op <= 0x99 ? kLong[op % 11] : byte();
        if (once) wait = once, once = 0;
        if (fixed) wait = fixed;
        last = wait;
        if (which < 12) {
          const int note = std::clamp(octave * 12 + which + (drums ? 0 : transpose), 0, 127);
          if (glide && key >= 0 && !drums) put(Event::Glide, key - note, uint32_t(glide));
          put(slur && sounding ? Event::Tie : Event::Note, 0, 0, note, 127);
          key = note, sounding = true, ++notes, lastNote = int(tick);
        }
        if (which == 13 && sounding) put(Event::Off, 0, 0, key), sounding = false;
        // (It is let go a little before the next one, unless they are tied together.)
        if (which < 13 && sounding && !slur && !full && wait > 2 && !tied(p, layers)) {
          tick += uint32_t(wait - 2), put(Event::Off, 0, 0, key), sounding = false, tick += 2;
        } else {
          tick += uint32_t(wait);
        }
        continue;
      }
      // Version 1 has its wider orders at E8 and up; the later ones have them behind a mark (FE, in version 2 FC).
      int meant = op;
      if (version == 2 && op == 0xFC) meant = 0xFE;
      else if (version == 2 && op == 0xFE) meant = 0xFF;
      if (version == 1 && op >= 0xE8) {
        switch (op) {
          case 0xE8: case 0xE9: case 0xEA: case 0xEB: case 0xEC: case 0xED: case 0xEE: case 0xEF: case 0xF0: case 0xF1:
            wide(op - 0xE8, byte, jump, drums, layers, passed, calls);
            if (gone) return;
            break;
          case 0xF2: put(Event::Program, byte()), put(Event::Shape, -1, 0, 0, 255); break;
          case 0xF4: put(Event::Program, byte()), put(Event::Shape, -1, 0, 0, 255), byte(); break;  // (a second sound laid over it)
          default: if (const int n = after(op, 0); n >= 0) p += size_t(n); else bad = true, why = op; break;
        }
        continue;
      }
      switch (meant) {
        case 0xA0: return;
        case 0xA1: put(Event::Program, byte()), put(Event::Shape, -1, 0, 0, 255); break;
        case 0xA2: once = byte(); break;
        case 0xA3: { const int v = byte() & 127; sets(loud, v), put(Event::Volume, v); break; }
        case 0xA4: { int over = byte(); if (!over) over = 256; put(Event::Lean, int8_t(byte()), uint32_t(over)); break; }
        case 0xA5: octave = byte(); break;
        case 0xA6: ++octave; break;
        case 0xA7: --octave; break;
        case 0xA8: put(Event::Expression, much(byte())); break;
        case 0xA9: { int over = byte(); if (!over) over = 256; put(Event::Expression, much(byte()), uint32_t(over)); break; }
        case 0xAA: { const int v = place(byte()); sets(side, v), put(Event::Pan, v); break; }
        case 0xAB: { int over = byte(); if (!over) over = 256; const int v = place(byte()); sets(side, v, uint32_t(over)), put(Event::Pan, v, uint32_t(over)); break; }
        case 0xAC: byte(); break;
        case 0xAD: put(Event::Shape, byte(), 0, 0, 0); break;
        case 0xAE: put(Event::Shape, byte(), 0, 0, 1); break;
        case 0xAF: put(Event::Shape, byte(), 0, 0, 2); break;
        case 0xB0: put(Event::Shape, byte(), 0, 0, 1), put(Event::Shape, byte(), 0, 0, 2); break;
        case 0xB1: put(Event::Shape, byte(), 0, 0, 3); break;
        case 0xB2: put(Event::Shape, byte(), 0, 0, 4); break;
        case 0xB3: put(Event::Shape, -1, 0, 0, 255); break;
        case 0xB4: { const int wait = byte(), rate = byte(), kind = byte(); put(Event::Sway, rate ? rate : 256, 0, wait, kind); break; }
        case 0xB5: put(Event::SwayDepth, byte()); break;
        case 0xB6: put(Event::SwayDepth, 0, 0, 0, 1); break;
        case 0xB7: put(Event::Shape, byte(), 0, 0, 5); break;
        case 0xB8: byte(), byte(), byte(); break;
        case 0xB9: byte(); break;
        case 0xBA: break;
        case 0xBB: put(Event::Shape, byte(), 0, 0, 6); break;
        case 0xBC: byte(), byte(); break;
        case 0xBD: byte(); break;
        case 0xBE: break;
        case 0xBF: put(Event::Shape, byte(), 0, 0, 7); break;
        case 0xC0: transpose = int8_t(byte()); break;
        case 0xC1: transpose += int8_t(byte()); break;
        case 0xC2: put(Event::Echo, 1); break;
        case 0xC3: put(Event::Echo, 0); break;
        case 0xC4: put(Event::Noise, 1); break;
        case 0xC5: put(Event::Noise, 0); break;
        case 0xC6: case 0xC7: break;
        case 0xC8: if (layers.size() < 8) layers.push_back({p, 0, tick}); else bad = true; break;
        case 0xC9: {
          int times = byte();
          if (!times) times = 256;
          if (layers.empty()) break;
          if (++layers.back().count < times) p = layers.back().at;
          else layers.pop_back();
          break;
        }
        case 0xCA:
          if (layers.empty()) break;
          if (tick <= layers.back().tick) { bad = true; break; }
          if (loopTo < 0) loopFrom = layers.back().tick, loopTo = tick;
          ++layers.back().count;
          p = layers.back().at;
          if (!s) return;
          break;
        case 0xCB: slur = full = false; put(Event::Noise, 0), put(Event::SwayDepth, 0, 0, 0, 1); break;
        case 0xCC: slur = true; break;
        case 0xCD: slur = false; break;
        case 0xCE: case 0xCF: byte(); break;
        case 0xD0: full = true; break;
        case 0xD1: full = false; break;
        case 0xD2: case 0xD3: byte(); break;
        case 0xD4: case 0xD5: case 0xD6: case 0xD7: break;
        case 0xD8: case 0xD9: {
          const int by = int8_t(byte());
          const double keys = 12 * std::log2(1 + by / (by >= 0 ? 128.0 : 256.0));
          tune = op == 0xD8 ? keys : tune + keys;
          tuned();
          break;
        }
        case 0xDA: { const int over = byte(); glide = over ? over : 256; break; }
        case 0xDB: glide = 0; break;
        case 0xDC: { const int by = int8_t(byte()); fixed = by ? std::clamp(last + by, 1, 255) : 0; break; }
        case 0xDD: { int over = byte(); if (!over) over = 256; put(Event::SwayDepth, byte(), uint32_t(over)); break; }
        case 0xDE: case 0xDF: byte(), byte(); break;
        case 0xE0: case 0xE1: case 0xE2: byte(); break;
        case 0xE4: case 0xE5: case 0xE6: byte(), byte(); break;
        case 0xFE: {
          const int more = byte();
          if (more < 32) wider |= 1u << more;
          if (more <= 0x09) {
            wide(more, byte, jump, drums, layers, passed, calls);
            if (gone) return;
            break;
          }
          switch (more) {
            case 0x0A: put(Event::Program, byte()); break;
            case 0x0B: { const int effect = byte(); if (version == 2) { byte(); break; } if (strikes && strikes->size() < 20000) strikes->push_back({tick, effect, loud.at(tick), side.at(tick)}); break; }
            case 0x0C: case 0x0D: break;
            case 0x0E: { const size_t to = jump(); if (calls.size() < 8) calls.push_back(p), p = to; else bad = true; break; }
            case 0x0F: if (calls.empty()) bad = true; else p = calls.back(), calls.pop_back(); break;
            case 0x10: byte(); break;
            case 0x11: break;
            case 0x12: { int over = byte(); if (!over) over = 256; const int v = byte() & 127; sets(loud, v, uint32_t(over)), put(Event::Volume, v, uint32_t(over)); break; }
            case 0x13: case 0x1A: case 0x1B: break;
            case 0x14: {
              int number = 0;
              if (version == 2) { const size_t at = jump(); if (splits) number = splits->emplace(at, int(splits->size()) & 15).first->second; }
              else number = byte() & 15;
              put(Event::Program, kSplit + number), put(Event::Shape, -1, 0, 0, 255);
              break;
            }
            case 0x15: case 0x16: byte(), byte(); break;
            case 0x19: byte(), byte(); if (version == 3) byte(); break;
            case 0x1C: byte(); break;
            case 0x1D: case 0x1E: case 0x1F: break;
            default: bad = true, why = 0xFE00 | more; break;
          }
          break;
        }
        default: bad = true, why = op; break;
      }
    }
  }
};

constexpr int kStruck = 24;  // so many voices for the effects (the game has twelve; the rest are only fading away)

// Puts the effects a song sets off into it. They run by a clock of their own, whatever the song's speed.
void akaoStruck(Ps2Score& s, const std::vector<uint8_t>& list, const std::array<AkaoSound, 256>& table, std::vector<AkaoTrack::Strike> strikes, double clock, int64_t from, int64_t stop) {
  const double speed = 0x66A8 / 65536.0 * clock;  // (its counts in a second)
  const std::vector<uint8_t> body(list.begin() + std::ptrdiff_t(kEffects), list.end());
  const size_t first = s.instruments.size();
  s.instruments.resize(first + 256);
  for (size_t i = 0; i < 256; ++i) {
    if (!table[i].there) continue;
    Tone t;
    t.sound = table[i].sound, t.root = table[i].root, t.adsr1 = table[i].adsr1, t.adsr2 = table[i].adsr2, t.strengthLow = 0;
    s.instruments[first + i].push_back(t);
  }
  // The song's own speed, to know which of its counts a moment falls on.
  std::vector<std::pair<int64_t, double>> speeds{{0, 96.0}};
  for (const Event& e : s.events) if (e.kind == Event::Tempo) speeds.push_back({e.tick, std::max(e.value, 1.0) * s.division / 60});
  std::stable_sort(speeds.begin(), speeds.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
  const auto later = [&](int64_t tick, double seconds) {
    double at = double(tick);
    size_t i = 0;
    while (i + 1 < speeds.size() && speeds[i + 1].first <= tick) ++i;
    for (; i + 1 < speeds.size(); ++i) {
      const double length = (double(speeds[i + 1].first) - at) / speeds[i].second;
      if (length >= seconds) break;
      seconds -= std::max(length, 0.0), at = double(speeds[i + 1].first);
    }
    return int64_t(std::llround(at + seconds * speeds[i].second));
  };
  std::stable_sort(strikes.begin(), strikes.end(), [](const auto& a, const auto& b) { return a.tick < b.tick; });
  const int channel = s.channels;
  s.channels += kStruck;
  std::vector<std::vector<std::pair<int64_t, int64_t>>> busy(kStruck);
  for (const auto& strike : strikes) {
    for (int voice = 0; voice < 2; ++voice) {
      const int at = u16(list, 0x10 + size_t(strike.effect) * 4 + size_t(voice) * 2);
      if (at == 0xFFFF || size_t(at) >= body.size()) continue;
      Ps2Score own;
      AkaoTrack t{body, &own, 0, size_t(at), 2000};
      t.clock = clock;
      t.run();
      if (!t.notes) continue;
      const int64_t end = later(strike.tick, (t.tick + 24) / speed), over = stop < INT64_MAX / 2 ? std::max<int64_t>(0, end - stop) : 0;
      // A voice that is free from here on, and (when the song goes round before the effect has ended) at the beginning too.
      int free = -1;
      for (int k = 0; k < kStruck && free < 0; ++k) {
        if (std::none_of(busy[size_t(k)].begin(), busy[size_t(k)].end(), [&](const auto& b) { return b.second > strike.tick || (over && b.first < from + over && b.second > from); })) free = k;
      }
      if (free < 0) continue;
      busy[size_t(free)].push_back({strike.tick, std::min(end, stop)});
      if (over) busy[size_t(free)].push_back({from, from + over});
      const auto put = [&](Event e) {
        e.channel = uint8_t(channel + free);
        if (int64_t(e.tick) >= stop) {
          if (e.kind == Event::Note || e.kind == Event::Tie) return;
          e.tick = uint32_t(int64_t(e.tick) - stop + from);
        }
        s.events.push_back(e);
      };
      const auto set = [&](Event::Kind kind, double value, int b = 0) { Event e; e.tick = strike.tick, e.kind = kind, e.value = value, e.b = uint8_t(b); put(e); };
      const auto side = [&](double v) { return std::clamp(v + strike.pan - 64, 0.0, 127.0); };
      set(Event::Echo, 0), set(Event::Noise, 0), set(Event::Fine, 0), set(Event::SwayDepth, 0, 1), set(Event::Glide, 0), set(Event::Shape, -1, 255);
      set(Event::Volume, 110 * strike.volume / 127), set(Event::Expression, 100), set(Event::Pan, side(64));
      for (Event e : own.events) {
        if (e.kind == Event::Tempo || e.kind == Event::Depth || (e.kind == Event::Program && e.value >= 256)) continue;
        if (e.kind == Event::Program) e.value += double(first);
        if (e.kind == Event::Volume) e.value *= strike.volume / 127;
        if (e.kind == Event::Pan) e.value = side(e.value);
        const int64_t begin = later(strike.tick, e.tick / speed);
        if (e.over) e.over = uint32_t(std::max<int64_t>(1, later(strike.tick, (e.tick + e.over) / speed) - begin));
        e.tick = uint32_t(begin);
        put(e);
      }
    }
  }
}

} // namespace

// Does a song set off effects, and what else is in it (for finding out about others)?
bool akaoStrikes(const std::vector<uint8_t>& d, uint32_t& wider) {
  wider = 0;
  if (akaoKind(d) != 1) return false;
  std::vector<AkaoTrack::Strike> strikes;
  for (int i = 0, n = 0; i < 32; ++i) {
    if (!(u32(d, 0x20) >> i & 1)) continue;
    const size_t at = 0x40 + size_t(n++) * 2;
    if (at + 2 > d.size()) break;
    AkaoTrack t{d, nullptr, i, at + u16(d, at), 480 * 60 * 30};
    t.strikes = &strikes;
    t.run();
    wider |= t.wider;
  }
  return !strikes.empty();
}

std::shared_ptr<Ps2Score> akaoScore(const std::vector<uint8_t>& d, const std::vector<std::vector<uint8_t>>& collections) {
  const int form = akaoKind(d), version = form == 3 ? 1 : form == 5 ? 2 : 3;
  if (form != 1 && form != 3 && form != 5) return nullptr;
  auto score = std::make_shared<Ps2Score>();
  Ps2Score& s = *score;
  s.channels = 32, s.division = 48, s.law = 'a', s.chip = 44100;
  s.echoKind = std::clamp<int>(u16(d, 8), 0, 6), s.echoDepth = 40;
  std::array<AkaoSound, 256> table;
  double clock = 240;
  const std::vector<uint8_t>* effects = nullptr;
  std::array<AkaoSound, 256> ofEffects;
  for (size_t i = 0; i < collections.size(); ++i) {
    const auto& c = collections[i];
    const int kind = akaoKind(c);
    // (The effects, and the sounds they are played with.)
    if (kind == 6 && c.size() > kEffects) {
      effects = &c;
      if (i + 1 < collections.size() && akaoKind(collections[i + 1]) == 2) akaoTable(s, collections[++i], ofEffects);
      continue;
    }
    if (kind == 2) akaoTable(s, c, table);
    if (kind == 4) akaoOldTable(s, c, 0x40, int(u32(c, 0x18)), akaoCount(c), c, 0x40 + size_t(akaoCount(c)) * 64, u32(c, 0x10), table);
    // (Final Fantasy VII: the list and the sounds are files of their own, the sounds behind their place and size.)
    if (kind == 0 && i + 1 < collections.size() && c.size() % 64 == 0) akaoOldTable(s, c, 0, 0, int(c.size() / 64), collections[i + 1], 16, u32(collections[i + 1], 0), table), ++i, clock = 33868800.0 / 8 / 17361;
  }
  s.instruments.assign(size_t(kDrums) + 1, {});
  const auto tone = [&](int number) {
    const AkaoSound& a = table[size_t(number & 255)];
    Tone t;
    t.sound = a.sound, t.root = a.root, t.adsr1 = a.adsr1, t.adsr2 = a.adsr2, t.strengthLow = 0;
    return t;
  };
  for (int i = 0; i < 256; ++i) if (table[size_t(i)].there) s.instruments[size_t(i)].push_back(tone(i));
  // What a region says of the sound's rise and fall, when it says anything.
  const auto shaped = [](Tone& t, int attack, int sustain, int kind, int release) {
    if (attack) t.adsr1 = uint16_t((t.adsr1 & 0x80FF) | (attack & 127) << 8);
    if (sustain) t.adsr2 = uint16_t((t.adsr2 & 0xE03F) | (sustain & 127) << 6);
    if (release) t.adsr2 = uint16_t((t.adsr2 & 0xFFE0) | (release & 31));
    (void)kind;
  };
  const auto regions = [&](size_t p, size_t number) {
    for (int n = 0; p + 8 <= d.size() && n < 128 && (u32(d, p) || u32(d, p + 4)) && (version == 3 || d[p] < 0x80); p += 8, ++n) {
      if (!table[d[p]].there || d[p + 1] > d[p + 2]) continue;
      Tone t = tone(d[p]);
      t.keyLow = d[p + 1], t.keyHigh = std::min<int>(d[p + 2], 127);  // (0xB3: no end)
      shaped(t, d[p + 3], d[p + 4], d[p + 5], d[p + 6]);
      t.volume = d[p + 7] ? d[p + 7] / 128.f : 1.f;
      s.instruments[size_t(kSplit) + number].push_back(t);
    }
  };
  if (const uint32_t split = version == 3 ? u32(d, 0x30) : 0) {
    const size_t at = 0x30 + size_t(split);
    for (size_t i = 0; i < 16 && at + i * 2 + 2 <= d.size(); ++i) {
      const int offset = u16(d, at + i * 2);
      if (offset == 0xFFFF) continue;
      regions(at + 32 + size_t(offset), i);
    }
  }
  if (const uint32_t drums = version == 3 ? u32(d, 0x34) : 0) {
    const size_t at = 0x34 + size_t(drums);
    for (size_t key = 0; key < 128 && at + key * 8 + 8 <= d.size(); ++key) {
      const size_t p = at + key * 8;
      if ((!u32(d, p) && !u32(d, p + 4)) || !table[d[p]].there) continue;
      Tone t = tone(d[p]);
      t.keyLow = t.keyHigh = int(key);
      t.root += double(key) - d[p + 1];
      shaped(t, d[p + 2], d[p + 3], d[p + 4], d[p + 5]);
      t.volume = d[p + 6] ? d[p + 6] / 128.f : 1.f;
      t.pan = d[p + 7] & 127, t.placed = true;
      t.echo = d[p + 7] & 128 ? 2 : 0;
      s.instruments[size_t(kDrums)].push_back(t);
    }
  }
  std::vector<size_t> tracks;
  std::map<size_t, int> kits, splits;
  for (int i = 0, n = 0; i < 32; ++i) {
    if (!(u32(d, version == 3 ? 0x20 : 0x10) >> i & 1)) continue;
    const size_t at = (version == 3 ? 0x40 : version == 2 ? 0x20 : 0x14) + size_t(n++) * 2;
    tracks.push_back(at + u16(d, at) + (version == 3 ? 0 : 2));
  }
  // How long each goes and where it goes round; the song goes round with the longest.
  int64_t loop = 0, from = 0, end = 0;
  int notes = 0, wrong = 0;
  for (size_t i = 0; i < tracks.size(); ++i) {
    AkaoTrack t{d, nullptr, int(i), tracks[i], 480 * 60 * 30};
    t.version = version, t.kits = &kits, t.splits = &splits, t.clock = clock;
    t.run();
    wrong += t.bad, notes += t.notes;
    if (t.loopTo > t.loopFrom && t.loopFrom >= 0) loop = std::max(loop, t.loopTo - t.loopFrom), from = std::max(from, t.loopFrom);
    else end = std::max<int64_t>(end, t.tick);
  }
  if (notes < 4 || wrong * 3 > int(tracks.size())) return nullptr;
  // (Tracks that end while others go round have ended before it.)
  if (loop > 0) from = std::max(from, std::min(end, from + loop));
  const int64_t stop = loop > 0 ? from + loop : end;
  std::vector<AkaoTrack::Strike> strikes;
  for (size_t i = 0; i < tracks.size(); ++i) {
    AkaoTrack t{d, &s, int(i), tracks[i], stop};
    t.version = version, t.kits = &kits, t.splits = &splits, t.clock = clock, t.strikes = &strikes;
    t.run();
  }
  for (const auto& [at, number] : splits) if (s.instruments[size_t(kSplit) + size_t(number)].empty()) regions(at, size_t(number));
  // The older songs' drums: twelve to a kit, five bytes each (the sound, its key, how loud, where; in version 2 one more:
  // with echo or without).
  const size_t each = version == 2 ? 6 : 5;
  s.instruments.resize(size_t(kDrums) + 1 + kits.size());
  for (const auto& [at, number] : kits) {
    for (size_t key = 0; key < 12 && at + key * each + each <= d.size(); ++key) {
      const size_t p = at + key * each;
      if (!u16(d, p + 2) || !table[d[p]].there) continue;
      for (int octave = 0; octave < 11; ++octave) {
        Tone t = tone(d[p]);
        t.keyLow = t.keyHigh = octave * 12 + int(key);
        t.root += t.keyLow - d[p + 1];
        t.volume = u16(d, p + 2) / 32767.f, t.alone = true;
        t.pan = d[p + 4] & 127, t.placed = true;
        if (version == 2) t.echo = d[p + 5] & 1 ? 2 : 0;
        if (t.keyLow < 128) s.instruments[size_t(kDrums) + 1 + size_t(number)].push_back(t);
      }
    }
  }
  if (effects && !strikes.empty()) akaoStruck(s, *effects, ofEffects, strikes, clock, from, loop > 0 ? stop : INT64_MAX);
  s.end = stop;
  if (loop > 0) {
    std::erase_if(s.events, [&](const Event& e) { return int64_t(e.tick) >= stop; });
    s.loopStart = from, s.loopEnd = stop;
  }
  s.clock = clock;
  s.finish();
  return score;
}
