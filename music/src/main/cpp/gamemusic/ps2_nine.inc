// "989snd", the sound driver of Sony's American studios (Jak and Daxter): a music bank holds the instruments, their
// sounds and one song, often cut into parts that start each other by a small script, with instruments that come and go
// as the game gets more dangerous. Here the script is run once, for one state of the game, and what it plays is written
// down as plain notes. What is known of the format comes from the OpenGOAL project's own player (ISC licence).
// (Part of ps2_music.cpp.)

namespace {

struct Nine {
  const std::vector<uint8_t>& d;
  Ps2Score& s;
  size_t midi, bank;
  int excite, pinned, pin;  // one setting the game holds still, whatever the script does to it

  struct Part {
    int id = 0, slot = 0, status = 0, ppq = 480;
    size_t start = 0, at = 0;
    double tempo = 500000, time = 0;  // microseconds a beat; when the next event comes
    std::array<bool, 16> mute{};
    std::vector<std::pair<int, int>> down;  // channel, key
    double began = 0;
    bool over = false;
  };
  struct Group { int basis = 0; std::vector<std::array<int, 3>> channels; };
  std::vector<std::unique_ptr<Part>> parts;
  std::array<int, 16> reg{};
  std::array<size_t, 16> macro{};
  std::array<Group, 16> groups;
  int segments = 0;
  bool multi = false, bad = false, started = false;
  std::set<std::pair<int, int>> asked;  // the settings the script and the groups look at, and where they matter
  std::set<int> own;                    // the script's own counters, and what it clears once it has acted on it
  double round = 0, roundFrom = 0;      // the longest part that came round, and when it began
  double now = 0;

  uint8_t b(size_t at) const { return at < d.size() ? d[at] : uint8_t(0); }
  void add(const Part& p, int channel, int kind, double value, int key = 0, int strength = 0) {
    Event e;
    e.tick = uint32_t(now / 1000 + 0.5), e.channel = uint8_t(p.slot * 16 + channel), e.kind = uint8_t(kind), e.value = value, e.a = uint8_t(key), e.b = uint8_t(strength);
    s.events.push_back(e);
  }
  void wait(Part& p) {
    uint32_t v = 0;
    for (int i = 0; i < 5; ++i) {
      const uint8_t c = b(p.at++);
      v = v << 7 | (c & 127);
      if (!(c & 128)) break;
    }
    p.time += v * p.tempo / p.ppq;
  }
  void begin(int id) {
    if (id < 0 || id >= segments) return;
    for (const auto& p : parts) if (!p->over && p->id == id) return;
    const size_t head = multi ? midi + u32(d, midi + 16 + size_t(id) * 4) : midi;
    if (head + 44 > d.size()) return;
    // (Some parts are there for other things than playing.)
    const int kind = multi ? u32(d, head + 40) >> 24 & 15 : 1;
    if (kind != 1 && kind != 3) return;
    int slot = 0;
    for (bool taken = true; taken && slot < 16; slot += taken) {
      taken = false;
      for (const auto& p : parts) taken |= !p->over && p->slot == slot;
    }
    if (slot >= 16) return;
    auto p = std::make_unique<Part>();
    p->id = id, p->slot = slot, p->start = p->at = head + u32(d, head + 24), p->tempo = std::max<uint32_t>(u32(d, head + 32), 1000), p->ppq = std::max<int>(int(u32(d, head + 36)), 1), p->time = p->began = now;
    for (int c = 0; c < 16; ++c) add(*p, c, Event::Volume, 127), add(*p, c, Event::Pan, 0), add(*p, c, Event::Program, 0), add(*p, c, Event::Bend, 0);
    wait(*p);
    parts.push_back(std::move(p));
    started = true;
  }
  void end(Part& p) {
    p.over = true;
    for (const auto& [channel, key] : p.down) add(p, channel, Event::Off, 0, key);
    p.down.clear();
  }
  void off(Part& p, int channel, int key) {
    add(p, channel, Event::Off, 0, key);
    std::erase(p.down, std::make_pair(channel, key));
  }

  void ask(int setting, int value) { if (value > 0 && value < 128) asked.emplace(setting > 16 ? setting & 15 : setting, value); }
  // The script in the notes. False: this part is over.
  bool script(Part& p, size_t& at, int depth = 0) {
    int skip = 0;
    bool goes = true, when = false;
    for (int steps = 0; steps < 4000; ++steps) {
      if (at >= d.size()) return bad = true, false;
      const int op = b(at++);
      const int x = b(at), y = b(at + 1);
      const auto run = [&] {  // whether this one counts; one that does not uses the "not" up
        if (!skip) return true;
        if (skip == 1) skip = 0;
        return false;
      };
      bool stop = false;
      switch (op) {
        // (Between 4 and 5: what is only done if the question before was answered with yes.)
        case 0x00: ask(16, x + 2); if (run() && excite <= x + 1) skip = 1; at += 1; break;
        case 0x01: ask(16, x + 1); if (run() && excite != x + 1) skip = 1; at += 1; break;
        case 0x02: ask(16, x + 1); if (run() && excite > x + 1) skip = 1; at += 1; break;
        case 0x03: if (run()) for (const auto& o : parts) if (!o->over && o->id == x) end(*o); at += 1; break;
        case 0x04: when = true; if (skip == 1) skip = 2; break;
        case 0x05: when = false; if (skip == 2) skip = 0; break;
        case 0x06: ask(x, y - 1); if (run() && reg[size_t(x & 15)] > y - 1) skip = 1; at += 2; break;
        case 0x07: ask(x, y + 1); if (run() && reg[size_t(x & 15)] < y + 1) skip = 1; at += 2; break;
        case 0x0B:
          macro[size_t(x & 15)] = at + 1;
          while (at < d.size() && b(at) != 0xF7) ++at;
          ++at;
          break;
        case 0x0C:
          if (run() && depth < 8 && macro[size_t(x & 15)]) {
            size_t from = macro[size_t(x & 15)];
            if (!script(p, from, depth + 1)) goes = false, stop = true;
          }
          at += 1;
          break;
        case 0x0D: if (run()) goes = false, stop = true, begin(reg[size_t(x & 15)] - 1); at += 1; break;
        case 0x0E: if (run()) begin(reg[size_t(x & 15)] - 1); at += 1; break;
        case 0x0F:
          if (skip) {
            while (at < d.size() && b(at) != 0xF7) ++at;
            ++at;
            if (skip == 1) skip = 0;
          } else {
            Group& g = groups[size_t(x & 15)];
            g.basis = y, g.channels.clear();
            for (at += 2; at + 3 < d.size() && b(at) != 0xF7; at += 3) g.channels.push_back({b(at), b(at + 1), b(at + 2)}), ask(g.basis ? g.basis - 1 : 16, b(at + 1));
            ++at;
          }
          break;
        case 0x10:
          if (run()) {
            const Group& g = groups[size_t(x & 15)];
            const int level = g.basis ? reg[size_t((g.basis - 1) & 15)] : excite;
            for (const auto& c : g.channels) p.mute[size_t(c[0] & 15)] = level < c[1] || level > c[2];
          }
          at += 1;
          break;
        case 0x11: if (run()) goes = false, stop = true, begin(x); at += 1; break;
        case 0x12: if (run()) begin(x); at += 1; break;
        case 0x13: if (y || when) own.insert(x & 15); if (run() && (x & 15) != pinned) reg[size_t(x & 15)] = y; at += 2; break;
        case 0x14: own.insert(x & 15); if (run() && reg[size_t(x & 15)] < 127) ++reg[size_t(x & 15)]; at += 1; break;
        case 0x15: own.insert(x & 15); if (run() && reg[size_t(x & 15)] > 0) --reg[size_t(x & 15)]; at += 1; break;
        case 0x16: ask(x, y); if (run() && reg[size_t(x & 15)] != y) skip = 1; at += 2; break;
        default: return bad = true, false;
      }
      if (b(at) == 0xF7) return ++at, goes;
      if (stop) return goes;
    }
    return bad = true, false;
  }

  void step(Part& p) {
    if (b(p.at) & 128) p.status = b(p.at++);
    const int channel = p.status & 15, x = b(p.at), y = b(p.at + 1);
    switch (p.status >> 4) {
      case 8: off(p, channel, x), p.at += 2; break;
      case 9:
        p.at += 2;
        if (!y) { off(p, channel, x); break; }
        if (p.mute[size_t(channel)]) break;
        add(p, channel, Event::Note, 0, x & 127, y & 127), p.down.emplace_back(channel, x & 127);
        break;
      case 11:
        p.at += 2;
        if (x == 7) add(p, channel, Event::Volume, y & 127);
        if (x == 10) add(p, channel, Event::Pan, y >= 64 ? 90 * (y - 64) / 63 : 90 * y / 64 + 270);
        break;
      case 12: add(p, channel, Event::Program, x), p.at += 1; break;
      case 13: off(p, channel, x), p.at += 1; break;  // (the short way to let go of a key)
      case 14: add(p, channel, Event::Bend, ((x & 127) | (y & 127) << 7) / 8192.0 - 1), p.at += 2; break;
      case 15:
        if (p.status == 0xFF) {
          if (x == 0x2F) {
            if (now - p.began > round) round = now - p.began, roundFrom = p.began;
            p.at = p.start, p.began = now, started = true;
            break;
          }
          if (x == 0x51) p.tempo = std::max(b(p.at + 2) << 16 | b(p.at + 3) << 8 | b(p.at + 4), 1000);
          p.at += size_t(y) + 2;
          break;
        }
        if (p.status == 0xF0 && x == 0x75) {
          size_t at = p.at + 1;
          const bool goes = script(p, at);
          p.at = at;
          if (!goes) { end(p); return; }
          break;
        }
        [[fallthrough]];
      default: bad = true; return;
    }
    if (p.at >= d.size()) { bad = true; return; }
    wait(p);
  }

  // Where every part is and what the script remembers: when that comes back, the song has come round.
  std::string state() const {
    std::vector<std::string> all;
    for (const auto& p : parts) if (!p->over) all.push_back(std::to_string(p->id) + "@" + std::to_string(p->at) + "+" + std::to_string(std::llround((p->time - now) * p->ppq / p->tempo)));
    std::sort(all.begin(), all.end());
    std::string text;
    for (const std::string& one : all) text += one + " ";
    for (int r : reg) text += std::to_string(r) + ",";
    return text;
  }
  void run() {
    std::map<std::string, double> been;
    int still = 0;  // steps in a row without time passing: a damaged part may hold nothing but its end
    begin(0);
    while (!bad && now < 15 * 60e6 && s.events.size() < 600000) {
      if (started) {
        started = false;
        const auto [was, fresh] = been.try_emplace(state(), now);
        if (!fresh && now > was->second + 1e6) {
          s.loopStart = int64_t(was->second / 1000 + 0.5), s.loopEnd = int64_t(now / 1000 + 0.5);
          break;
        }
      }
      Part* next = nullptr;
      for (const auto& p : parts) if (!p->over && (!next || p->time < next->time)) next = p.get();
      if (!next) break;
      if (next->time > now) still = 0;
      else if (++still > 200000) { bad = true; break; }
      now = std::max(now, next->time);
      step(*next);
      std::erase_if(parts, [](const auto& p) { return p->over; });
    }
    // (Parts of different lengths that never meet again: once through the longest.)
    if (s.loopEnd < 0 && now >= 15 * 60e6 && round > 10e6) s.loopStart = int64_t(roundFrom / 1000 + 0.5), s.loopEnd = int64_t((roundFrom + round) / 1000 + 0.5);
  }
};

} // namespace

int nineSongs(const uint8_t* h, size_t size) {
  if (size < 0x40 || (h[0] != 1 && h[0] != 3) || h[1] || h[2] || h[3] || h[4] != 3 || h[5] || h[6] || h[7] || h[8] != 0x20 || h[9] || std::memcmp(h + 0x20, "SBv2", 4) != 0) return 0;
  return std::min<int>(h[0x34] | h[0x35] << 8, 16);
}

static std::shared_ptr<Ps2Score> nineScore(const std::vector<uint8_t>& d, int index, std::set<std::pair<int, int>>* asked) {
  if (nineSongs(d.data(), d.size()) == 0) return nullptr;
  const size_t bank = u32(d, 8), samples = u32(d, 16);
  // (The song is a file in the file, with a small head of its own.)
  const size_t midi = u32(d, 24) + (u32(d, u32(d, 24)) == 2 ? u32(d, u32(d, 24) + 8) : 0);
  const int song = index >> 12, setting = index >> 7 & 31, value = index & 127, programs = u16(d, bank + 0x16);
  const size_t sound = bank + u32(d, bank + 0x1C) + size_t(song) * 28, rows = bank + u32(d, bank + 0x20);
  if (song >= u16(d, bank + 0x14) || sound + 28 > d.size() || samples >= d.size() || midi + 44 > d.size() || programs > 512 || rows + size_t(programs) * 8 > d.size()) return nullptr;
  auto score = std::make_shared<Ps2Score>();
  Ps2Score& s = *score;
  s.nine = true, s.echoKind = 0, s.echoDepth = 0, s.division = 1000, s.channels = 256;
  s.volume = std::clamp<int>(int16_t(u16(d, sound + 16)), 0, 127) / 127.0;
  s.instruments.assign(size_t(std::max(programs, 1)), {});
  for (int i = 0; i < programs; ++i) {
    const size_t row = rows + size_t(i) * 8;
    for (int k = 0; k < d[row]; ++k) {
      const size_t t = bank + u32(d, row + 4) + size_t(k) * 24;
      if (t + 24 > d.size()) break;
      Tone one;
      const int centre = int8_t(d[t + 2]), fine = int8_t(d[t + 3]);
      one.volume = std::max<int>(int8_t(d[row + 1]), 0) / 127.f * std::max<int>(int8_t(d[t + 1]), 0) / 127.f;
      // (A centre below zero: the sound is meant for the chip's own 48000 a second, else for 44100.)
      one.root = (centre < 0 ? -centre : centre) - fine / 128.0 + (centre < 0 ? 0 : 12 * std::log2(48000 / 44100.0));
      one.pan = int16_t(u16(d, row + 2)) + int16_t(u16(d, t + 4)) + int16_t(u16(d, sound + 20));
      one.keyLow = std::max<int>(int8_t(d[t + 6]), 0), one.keyHigh = std::max<int>(int8_t(d[t + 7]), 0);
      one.bendDown = std::abs(int8_t(d[t + 8])), one.bendUp = std::abs(int8_t(d[t + 9]));
      one.adsr1 = u16(d, t + 10), one.adsr2 = u16(d, t + 12), one.sound = u32(d, t + 16);
      if (one.sound < u32(d, 20)) s.instruments[size_t(i)].push_back(one);
    }
  }
  s.body.assign(d.begin() + int64_t(samples), d.begin() + int64_t(std::min(d.size(), samples + u32(d, 20))));
  Event tempo;
  tempo.kind = Event::Tempo, tempo.value = 60;
  s.events.push_back(tempo);
  auto nine = std::make_unique<Nine>(Nine{d, s, midi, bank, setting == 16 ? value : 0, value && setting < 16 ? setting : -1, value});
  nine->multi = u32(d, sound) == 5, nine->segments = nine->multi ? d[midi + 7] : 1;
  if (nine->pinned >= 0) nine->reg[size_t(nine->pinned)] = value;
  if (u32(d, sound) != 4 && u32(d, sound) != 5) return nullptr;
  nine->run();
  if (nine->bad) return nullptr;
  if (asked) for (const auto& one : nine->asked) if (!nine->own.contains(one.first)) asked->insert(one);
  return score;
}

std::shared_ptr<Ps2Score> nineScore(const std::vector<uint8_t>& bank, int index) { return nineScore(bank, index, nullptr); }

std::vector<int> nineVariants(const std::vector<uint8_t>& d, int song) {
  std::vector<int> found;
  std::set<std::pair<int, int>> asked;
  const auto plain = nineScore(d, song << 12, &asked);
  if (!plain) return found;
  std::vector<int> tries;
  // (Setting 0 is the place the player is in, 1 the usual one: at 0 the lead is left out.)
  const bool places = asked.contains({0, 1});
  if (!places) tries.push_back(song << 12);
  for (const auto& [setting, value] : asked) tries.push_back(song << 12 | setting << 7 | value);
  // What a version plays; one is only worth having if it is different enough from those before it.
  std::vector<std::map<std::array<int, 3>, int>> kept;
  for (const int index : tries) {
    if (found.size() >= 12) break;
    const auto score = nineScore(d, index);
    if (!score) continue;
    std::map<std::array<int, 3>, int> notes;
    std::array<int, 256> program{};
    int all = 0;
    for (const Event& e : score->events) {
      if (score->loopEnd >= 0 && int64_t(e.tick) >= score->loopEnd) break;
      if (e.kind == Event::Program) program[e.channel] = int(e.value);
      if (e.kind == Event::Note) ++notes[{program[e.channel], e.a, int(e.tick / 4000)}], ++all;
    }
    if (all < 8) continue;
    bool fresh = true;
    for (const auto& other : kept) {
      int apart = 0;
      for (const auto& [key, n] : notes) {
        const auto it = other.find(key);
        apart += std::abs(n - (it == other.end() ? 0 : it->second));
      }
      for (const auto& [key, n] : other) if (!notes.contains(key)) apart += n;
      fresh &= apart * 25 > all;
    }
    if (fresh) found.push_back(index), kept.push_back(std::move(notes));
  }
  if (found.empty()) found.push_back(song << 12);
  return found;
}
