// PlayStation 1, tri-Ace's songs (Star Ocean: The Second Story, Valkyrie Profile), each squeezed ("SLZ") with its instruments
// behind it. What lies where in the files was first told by VGMTrans (zlib licence), after so2mml by "Sound Tester 774"; how
// loud, how high and how long a note is was read from the players in the games' own programs.

namespace {

// How the driver is told to play a note's sound: from which bank tone, and how far from the keys it was written for.
struct AceTone {
  int low = 0, high = 127, soft = 0, hard = 127;
  uint32_t sound = 0;
  int loud = 0, keys = 0, fine = 0;
  int drumKey = 0, drumLong = 0, drumPan = 64;
};
struct AceInstrument { uint16_t one = 0x00FF, two = 0x5FC0; std::vector<AceTone> tones; };
using AceBank = std::map<int, AceInstrument>;

// What follows each order from 0x80 on, itself and the wait included (0: there is no such order).
constexpr uint8_t kAceBytes[32] = {1, 3, 3, 4, 3, 3, 3, 3, 3, 3, 3, 0, 0, 1, 2, 2, 3, 3, 3, 3, 5, 3, 3, 6, 0, 3, 3, 7, 0, 0, 3, 0};

struct AceSong {
  const std::vector<uint8_t>& d;
  const AceBank& bank;
  Ps2Score* s = nullptr;  // null: only how long it is
  std::map<std::array<int, 4>, int>* made = nullptr;
  int64_t stop = 0;
  int channels = 24;      // (the tracks that play another's notes once more come behind them)
  int64_t loopFrom = -1, loopTo = -1, longest = 0, lastNote = 0;  // (the last two: of the tracks that end)
  int notes = 0, wrong = 0;
  int beats = 120;

  // Four voices of a chord may sound on one track; each is known by its key.
  struct Held { int key = 0; int64_t until = 0; int number = 0; };
  struct Track {
    int channel = 0, flags = 0, shift = 0;
    size_t list = 0, p = 0;      // the list of its pieces, and where it is in one
    int piece = 0;
    int64_t tick = 0, last = 0;
    int always = 0, strong = 0;  // how long, how loud, once told for all notes to come
    int program = -1, one = 0, two = 0;
    int backPiece = 0, left = 255;
    size_t back = 0;
    int64_t backTick = 0;
    int wait = 48, deep = 20, step = 4, side = 64;
    int copy[5] = {};
    bool copied = false, loops = false;
    std::vector<Held> held;
  };

  void put(const Track& t, Event::Kind kind, double value, int a = 0, int b = 0, int64_t at = -1) const {
    if (!s) return;
    Event e;
    e.tick = uint32_t(at < 0 ? t.tick : at), e.kind = kind, e.channel = uint8_t(t.channel), e.a = uint8_t(a), e.b = uint8_t(b), e.value = value;
    s->events.push_back(e);
  }
  // The driver sets a timer for 48 steps to a beat; below 80 beats it runs twice as fast and lets every second one pass.
  void tempo(const Track& t, int v) const {
    int a = std::clamp(beats + (v < 0 ? (beats * v) >> 7 : (beats * v) >> 6), 1, 240), every = 1;
    while (a < 80) a *= 2, every *= 2;
    put(t, Event::Tempo, 4233600.0 / (125000000 / (24 * a)) / every * 60 / 48);
  }
  // The sound for this key and strength, as an instrument of its own.
  int tone(const Track& t, int key, int strong, const AceTone*& found) const {
    const auto i = bank.find(t.program);
    if (i == bank.end() || i->second.tones.empty()) return -1;
    const int at = t.flags & 0x80 ? key : key + t.shift;
    found = &i->second.tones[0];
    for (const AceTone& a : i->second.tones) if (at >= a.low && at <= a.high && strong >= a.soft && strong <= a.hard) { found = &a; break; }
    if (!s) return 0;
    const int played = (t.flags & 0x40 ? found->drumKey : key) + (t.flags & 0x80 ? 0 : t.shift) + found->keys;
    int octaves = 0;
    while (played + octaves * 12 < 0) ++octaves;
    while (played + octaves * 12 >= 84) --octaves;
    const int shift = (t.flags & 0x80 ? 0 : t.shift) + found->keys + octaves * 12;
    const auto [slot, fresh] = made->try_emplace({t.program, int(found - i->second.tones.data()), shift, 0}, int(s->instruments.size()));
    if (fresh) {
      Tone own;
      own.sound = found->sound, own.keyHigh = 255, own.strengthLow = 0;
      own.root = 60 - 12 * std::log2(4286 / 4096.0 * 44100 / 48000) - shift - found->fine / 64.0;
      own.volume = float(found->loud * 128 * 96 / 2097152.0 / 16384);
      s->instruments.push_back({own});
    }
    return slot->second;
  }

  void note(Track& t, int key, int length, int strong) {
    if (t.flags & 1) return;  // (a silent track)
    ++notes;
    const AceTone* a = nullptr;
    const int number = tone(t, key, strong, a);
    if (number < 0) { ++wrong; return; }
    if (t.flags & 0x40) key = a->drumKey, length = a->drumLong;
    if (!t.loops) t.last = t.tick;
    std::erase_if(t.held, [&](const Held& h) { return h.until <= t.tick; });
    const int64_t until = length ? t.tick + length : INT64_MAX;
    // (The same key while it still sounds: it only goes on for longer.)
    if (!(t.flags & 0x40)) for (Held& h : t.held) if (h.key == key) { h.until = until; if (s) ends_[size_t(h.number)].first = until; return; }
    t.held.push_back({key, until, 0});
    if (!s) return;
    t.held.back().number = int(ends_.size());
    ends_.push_back({until, {t.channel, key}});
    put(t, Event::Program, number);
    put(t, Event::Registers, double(uint32_t(t.two) << 16 | uint32_t(t.one)));
    put(t, Event::Pan, t.flags & 0x40 ? a->drumPan : t.flags & 2 ? std::clamp((key - 32) * 2, 0, 127) : t.side);
    put(t, Event::Note, 0, key, strong);
  }
  std::vector<std::pair<int64_t, std::pair<int, int>>> ends_;

  // The next piece of the track; false: there is none.
  bool turn(Track& t) const {
    const size_t at = t.list + size_t(t.piece) * 2;
    if (at + 2 > d.size() || u16(d, at) == 0xFFFF || u16(d, at) >= d.size()) return false;
    t.p = u16(d, at), t.always = t.strong = 0;
    return true;
  }

  void run(Track t, int depth = 0) {
    if (!turn(t) && !t.copied) return;
    for (int64_t steps = 0; steps < 2000000 && t.tick < stop; ++steps) {
      if (t.p + 8 > d.size() + 7) { ++wrong; break; }
      const auto b = [&](int i) { return t.p + size_t(i) < d.size() ? int(d[t.p + size_t(i)]) : 0; };
      const int op = b(0);
      if (op < 0x80) {
        const int wait = b(1);
        int more = 2;
        const int length = t.always ? t.always : b(more++), strong = t.strong ? t.strong : b(more++);
        t.p += size_t(more);
        note(t, op, length, strong);
        t.tick += wait;
        continue;
      }
      const int size = op < 0xA0 ? kAceBytes[op - 0x80] : 0;
      if (!size) { ++wrong; break; }
      const int v = b(2);
      if (op == 0x80) {
        ++t.piece;
        if (!turn(t)) break;
        continue;
      }
      switch (op) {
        case 0x82: tempo(t, int8_t(v)); break;
        case 0x83: {
          t.program = v | b(3) << 8;
          const auto i = bank.find(t.program);
          if (i != bank.end()) t.one = i->second.one, t.two = i->second.two;
          break;
        }
        case 0x84: put(t, Event::Bend, int8_t(v) / 64.0); break;
        case 0x85: put(t, Event::Volume, v); break;
        case 0x86: put(t, Event::Expression, v); break;
        case 0x87: t.side = v; break;
        case 0x89: put(t, Event::Pedal, v ? 1 : 0); break;
        case 0x8A: put(t, Event::Depth, std::min(v, 127)); break;
        case 0x8D: t.backPiece = t.piece, t.back = t.p + 1, t.left = 255, t.backTick = t.tick; break;
        case 0x8E: {
          if (t.left == 255) t.left = b(1);
          const bool ever = t.left == 0;
          t.left = (t.left - 1) & 255;
          if (t.left == 0 || !t.back) break;
          if (ever && !t.copied && t.tick > t.backTick) {
            loopFrom = std::max(loopFrom, t.backTick), loopTo = std::max(loopTo, t.tick - t.backTick), t.loops = true;
            if (!s) return;
          }
          if (t.tick <= t.backTick) return;
          t.piece = t.backPiece, t.p = t.back, t.backTick = t.tick;
          continue;
        }
        case 0x8F: t.tick += b(1); break;
        case 0x90: put(t, Event::Echo, v ? 1 : 0); break;
        case 0x92: put(t, Event::Shape, v & 3); break;
        case 0x93: put(t, Event::SwayDepth, v ? 1 : 0); break;
        case 0x94: put(t, Event::Sway, b(4), v, b(3)); break;
        case 0x95: put(t, Event::Fine, int8_t(v) / 64.0); break;
        case 0x96: put(t, Event::BendRange, v); break;
        case 0x97: t.one = v | b(3) << 8, t.two = b(4) | b(5) << 8, put(t, Event::Registers, double(uint32_t(t.two) << 16 | uint32_t(t.one))); break;
        case 0x9A:
          // The track once more from here on: later, a little off the key, softer and at another place.
          if (v && !t.copied && s && depth == 0 && channels < 48) {
            Track again = t;
            again.channel = channels++, again.copied = true, again.held.clear();
            again.p += 3, again.shift += int8_t(t.copy[1]), again.side = t.copy[4];
            for (const Event& e : std::vector<Event>(s->events)) {
              // (What the track has been told so far holds for the copy too.)
              if (e.channel != t.channel || int64_t(e.tick) > t.tick) continue;
              if (e.kind == Event::Bend || e.kind == Event::Expression || e.kind == Event::BendRange || e.kind == Event::Echo || e.kind == Event::Sway || e.kind == Event::SwayDepth || e.kind == Event::Shape) {
                Event same = e;
                same.channel = uint8_t(again.channel), same.tick = uint32_t(t.tick);
                s->events.push_back(same);
              }
            }
            put(again, Event::Volume, t.copy[3]), put(again, Event::Fine, int8_t(t.copy[2]) / 64.0);
            again.tick += b(1) + t.copy[0];
            run(again, 1);
          } else if (!v && t.copied) {
            longest = std::max(longest, t.tick);
            return;
          }
          break;
        case 0x9B: for (int i = 0; i < 5; ++i) t.copy[i] = b(2 + i); break;
        case 0x9E: t.always = b(1), t.strong = b(2); break;
        default: break;
      }
      t.p += size_t(size);
      if (op != 0x8D && op != 0x8E && op != 0x8F && op != 0x9E && size > 1) t.tick += b_wait(t, size);
    }
    longest = std::max(longest, t.tick), lastNote = std::max(lastNote, t.last);
  }
  int b_wait(const Track& t, int size) const { return d[t.p - size_t(size) + 1]; }

  // The last slots, behind empty ones, hold what is heard of the place itself (wind, water, birds): the game puts it beside
  // the music, it is no part of it. How many slots are music:
  int music() const {
    const size_t head = u16(d, 8);
    const auto used = [&](int i) { const size_t at = head + size_t(i) * 6; return at + 6 <= d.size() && !(d[at] & 1) && u16(d, at + 4) != 0; };
    int last = 24;
    while (last > 0 && used(last - 1) && d[head + size_t(last - 1) * 6] & 0x80) --last;
    if (last == 24 || last == 0 || used(last - 1)) return 24;
    // (Unless all the rest is of that kind too: then it is the sound of a place, and nothing else.)
    for (int i = 0; i < last; ++i) {
      if (!used(i)) continue;
      for (size_t p = u16(d, u16(d, head + size_t(i) * 6 + 4)), n = 0; n < 12 && p + 3 < d.size() && d[p] >= 0x81 && d[p] < 0xA0 && kAceBytes[d[p] - 0x80]; p += kAceBytes[d[p] - 0x80], ++n) {
        if (d[p] == 0x83 && d[p + 3] != 8) return last;
      }
    }
    return 24;
  }

  void all() {
    const size_t head = u16(d, 8);
    for (int i = 0, slots = music(); i < slots; ++i) {
      const size_t at = head + size_t(i) * 6;
      if (at + 6 > d.size() || !u16(d, at + 4)) continue;
      Track t;
      t.channel = i, t.flags = d[at], t.shift = int8_t(d[at + 2]), t.tick = d[at + 3], t.list = u16(d, at + 4);
      run(t);
    }
  }
};

} // namespace

int64_t aceSize(const std::vector<uint8_t>& d) {
  if (d.size() < 24 || d[0] != 'S' || d[1] != 'L' || d[2] != 'Z' || d[3] > 3) return 0;
  const uint32_t small = u32(d, 4), whole = u32(d, 8);
  if (small < 32 || small > 0x30000 || whole > 0x30000 || (whole && small > whole + 16)) return 0;
  // (A song begins with FF FF, which cannot be squeezed.)
  const size_t first = d[3] == 0 ? 16 : d[3] == 3 ? 18 : 17;
  return d[first] == 0xFF && d[first + 1] == 0xFF ? 16 + int64_t(small) : 0;
}

std::vector<uint8_t> aceOpened(const std::vector<uint8_t>& d) {
  std::vector<uint8_t> out;
  if (d.size() < 24) return out;
  const size_t whole = u32(d, 8) ? std::min<size_t>(u32(d, 8), 0x40000) : 0x40000;
  size_t p = 16;
  if (d[3] == 0) {
    out.assign(d.begin() + 16, d.begin() + std::ptrdiff_t(std::min(d.size(), 16 + whole)));
    return out;
  }
  const int bits = d[3] == 3 ? 16 : 8;
  while (out.size() < whole && p + 1 < d.size()) {
    uint32_t flags = d[p++];
    if (bits == 16) flags |= uint32_t(d[p++]) << 8;
    for (int i = 0; i < bits && out.size() < whole; ++i, flags >>= 1) {
      if (flags & 1) {
        for (int k = 0; k < (bits == 16 ? 2 : 1); ++k) if (p < d.size()) out.push_back(d[p++]);
        continue;
      }
      if (p + 1 >= d.size()) return out;
      int a = d[p], b = d[p + 1];
      if (!a && !b) return out;
      p += 2;
      if (d[3] == 2 && b >= 0xF0) {
        int times = (b & 15) + 3;
        if (b == 0xF0) times = a + 0x13, a = p < d.size() ? d[p++] : 0;
        out.insert(out.end(), size_t(times), uint8_t(a));
      } else {
        const size_t back = size_t(b & 15) << 8 | size_t(a);
        if (!back || back > out.size()) return {};
        for (int k = 0; k < (b >> 4) + 3; ++k) out.push_back(out[out.size() - back]);
      }
    }
  }
  return out;
}

int aceNumber(const std::vector<uint8_t>& song) { return song.size() > 6 ? u16(song, 4) : 0; }

int64_t aceBankSize(const std::vector<uint8_t>& d) {
  if (d.size() < 12) return 0;
  const uint32_t whole = u32(d, 0), head = u16(d, 4);
  return head > 0x20 && head <= 0x4000 && !(head & 3) && whole > head + 16 && whole <= 0x80000 ? whole : 0;
}

std::shared_ptr<Ps2Score> aceScore(const std::vector<uint8_t>& packed, const std::vector<std::vector<uint8_t>>& files) {
  const std::vector<uint8_t> d = aceOpened(packed);
  if (d.size() < 0xD6 || u16(d, 0) != 0xFFFF || size_t(u16(d, 8)) + 144 > d.size()) return nullptr;
  auto score = std::make_shared<Ps2Score>();
  Ps2Score& s = *score;
  AceBank bank;
  for (const auto& f : files) {
    const int64_t size = aceBankSize(f);
    if (!size || int64_t(f.size()) < size) continue;
    const size_t head = u16(f, 4);
    if (u32(f, head - 4) != 0xFFFFFFFF) continue;
    const uint32_t begin = uint32_t(s.body.size());
    s.body.insert(s.body.end(), f.begin() + std::ptrdiff_t(head), f.begin() + std::ptrdiff_t(size));
    s.body.resize((s.body.size() + 15) / 16 * 16);
    for (size_t at = 12; at + 8 <= head && u16(f, at) != 0xFFFF;) {
      AceInstrument one;
      const int number = u16(f, at), tones = f[at + 7];
      one.one = u16(f, at + 2), one.two = u16(f, at + 4);
      at += 8;
      for (int i = 0; i < tones && at + 20 <= head; ++i, at += 20) {
        AceTone t;
        t.low = f[at], t.high = f[at + 1], t.soft = f[at + 2], t.hard = f[at + 3];
        const uint32_t sound = u32(f, at + 4);
        if (sound + 16 > size - int64_t(head)) continue;
        t.sound = begin + sound, t.loud = f[at + 12], t.keys = int8_t(f[at + 13]), t.fine = int8_t(f[at + 14]);
        t.drumKey = f[at + 15], t.drumLong = f[at + 16], t.drumPan = f[at + 17];
        one.tones.push_back(t);
      }
      bank.emplace(number, std::move(one));
    }
  }
  if (bank.empty()) return nullptr;
  s.channels = 48, s.division = 48, s.law = 'y', s.chip = 44100;
  s.echoKind = d[0x13] <= 6 ? d[0x13] : 0, s.echoDepth = 64;
  AceSong plan{d, bank};
  plan.beats = std::max<int>(1, d[15]), plan.stop = 48 * 60 * 30 * 4;
  plan.all();
  if (plan.notes < 4 || plan.wrong * 3 > plan.notes) return nullptr;
  const bool loops = plan.loopTo > 0;
  if (loops) plan.loopFrom = std::max(plan.loopFrom, std::min(plan.lastNote, plan.loopFrom + plan.loopTo));
  std::map<std::array<int, 4>, int> made;
  AceSong song{d, bank};
  song.s = &s, song.made = &made, song.beats = plan.beats;
  song.stop = loops ? plan.loopFrom + plan.loopTo : plan.longest;
  AceSong::Track first;
  song.tempo(first, 0);
  for (int i = 0; i < s.channels; ++i) first.channel = i, song.put(first, Event::BendRange, 12), song.put(first, Event::Sway, 4, 48, 20);
  song.all();
  for (const auto& [until, who] : song.ends_) {
    if (until > song.stop) continue;
    Event e;
    e.tick = uint32_t(until), e.kind = Event::Off, e.channel = uint8_t(who.first), e.a = uint8_t(who.second);
    s.events.push_back(e);
  }
  // (At one moment the notes that end go first, then the track's orders as they were written.)
  std::stable_sort(s.events.begin(), s.events.end(), [](const Event& a, const Event& b) { return a.tick != b.tick ? a.tick < b.tick : (a.kind == Event::Off) > (b.kind == Event::Off); });
  s.end = song.stop;
  if (loops) {
    std::erase_if(s.events, [&](const Event& e) { return int64_t(e.tick) >= song.stop; });
    s.loopStart = plan.loopFrom, s.loopEnd = song.stop;
  }
  return score;
}
