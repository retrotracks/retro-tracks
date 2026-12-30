// Paper Mario's songs (Intelligent Systems; included in n64_music.cpp). One file, "SBN ", holds the rest: "BGM " (songs),
// "BK  " (instruments with their samples), "PRG " and "PER " (instruments and drums every song may use) and "INIT", which
// bank goes where and which three banks a song brings along.
//
//   BGM: up to four compositions, each a list of phrases to play and loops round them; a phrase has 16 tracks. 48 ticks a
//   beat; volumes multiply plainly (our player squares them, as Nintendo's library does: hence paperLevel). A track keeps its
//   instrument and volumes from one phrase to the next; a phrase is as long as its first track.

int paperLevel(double share) { return std::clamp(int(std::lround(std::sqrt(std::max(0.0, share)) * 127)), 0, 127); }

struct PaperTrack {
  int patch = -1, own = -1;                                       // own: an instrument asked for by itself stays
  int coarse = 0, fine = 0, tune = 0;                             // semitones, cents, cents
  double sub = 1, all = 1, last = 1;                              // volumes: its own, the track's, what a drum had
  double from = 1;                                                // `all` on its way there, since when and for how long
  uint32_t since = 0, during = 0;
  double allAt(uint32_t when) const { return when < since + during ? from + (all - from) * (double(when) - since) / during : all; }
  int pan = 64, echo = 0;
  int program = -1, volume = -1, side = -1, wet = -1, bend = 8192;  // as last written down
};

void paper(N64Rom& rom) {
  const uint8_t* d = rom.at(0);
  const size_t size = rom.size();
  size_t top = 0;
  std::vector<std::pair<size_t, size_t>> files;  // place, length
  for (size_t o = 0x1000; o + 0x40 <= size && files.empty(); o += 16) {
    if (std::memcmp(d + o, "SBN ", 4)) continue;
    const uint32_t list = be32(d + o + 0x10), count = be32(d + o + 0x14), init = be32(d + o + 0x24);
    if (list != 0x40 || count < 8 || count > 4096 || o + list + count * 8 > size || o + size_t(init) + 0x20 > size || std::memcmp(d + o + init, "INIT", 4)) continue;
    top = o + init;
    for (uint32_t i = 0; i < count; ++i) {
      const size_t at = o + be32(d + o + list + i * 8), length = be32(d + o + list + i * 8 + 4) & 0xFFFFFF;
      files.emplace_back(at + length <= size ? at : 0, at + length <= size ? length : 0);
    }
  }
  if (files.empty()) return;
  auto tagged = [&](size_t i, const char* tag) { return i < files.size() && files[i].second >= 0x24 && !std::memcmp(d + files[i].first, tag, 4); };
  // Where each bank goes, and the banks of its own a song brings.
  std::map<int, size_t> banks;
  for (int k = 0; k < u16(d + top + 10) / 4; ++k) {
    const uint8_t* e = d + top + u16(d + top + 8) + k * 4;
    if (tagged(size_t(u16(e)), "BK  ")) banks[e[3] << 4 | e[2]] = files[size_t(u16(e))].first;
  }
  std::map<size_t, std::array<int, 3>> brings;
  for (int k = 0; k < u16(d + top + 14) / 8; ++k) {
    const uint8_t* e = d + top + u16(d + top + 12) + k * 8;
    brings.try_emplace(size_t(u16(e)), std::array<int, 3>{u16(e + 2), u16(e + 4), u16(e + 6)});
  }
  size_t shared = 0, drums = 0;
  for (size_t i = 0; i < files.size(); ++i) if (tagged(i, "PRG ")) shared = files[i].first + 16; else if (tagged(i, "PER ")) drums = files[i].first + 16;
  // How long the steps of an envelope take, in millionths of a second: a table in the game's code, 60 seconds first.
  std::vector<uint32_t> times;
  for (size_t o = 0x1000; o + 400 < std::min<size_t>(size, 0x200000) && times.empty(); o += 4) {
    if (be32(d + o) != 59995500 || be32(d + o + 4) != 54998750) continue;
    for (int i = 0; i < 100; ++i) times.push_back(be32(d + o + size_t(i) * 4));
  }
  if (times.empty()) return;

  for (size_t f = 0; f < files.size(); ++f) {
    if (!tagged(f, "BGM ") || scanStopped()) continue;
    const size_t file = files[f].first, end = file + files[f].second;
    const uint8_t* h = d + file;
    const size_t songDrums = file + size_t(u16(h + 0x1C)) * 4, voices = file + size_t(u16(h + 0x20)) * 4;
    const int drumCount = u16(h + 0x1E), voiceCount = u16(h + 0x22);
    std::map<int, size_t> here = banks;
    if (auto b = brings.find(f); b != brings.end())
      for (int k = 0; k < 3; ++k) if (b->second[size_t(k)] && tagged(size_t(b->second[size_t(k)]), "BK  ")) here[k] = files[size_t(b->second[size_t(k)])].first;
    std::set<int> known;
    for (int version = 0; version < 4; ++version) {
      const int place = u16(h + 0x14 + version * 2);
      const size_t list = file + size_t(place) * 4;
      if (!place || list + 4 > end || !known.insert(place).second) continue;
      // The phrases in their order; a loop that never ends is where the song goes round.
      std::vector<size_t> phrases;
      std::map<int, std::pair<size_t, size_t>> loops;  // by label: where in the list, how many phrases before it
      std::map<size_t, int> turns;
      int64_t round = -1;
      for (size_t p = list, steps = 0; p + 4 <= end && steps < 4000 && phrases.size() < 2000; ++steps) {
        const uint32_t w = be32(d + p);
        p += 4;
        if (!w) break;
        const int label = int(w & 31), count = int(w >> 5 & 0x7F);
        if (w >> 28 == 1) {
          phrases.push_back(list + size_t(w & 0xFFFF) * 4);
        } else if (w >> 28 == 3) {
          loops[label] = {p, phrases.size()};
        } else if (w >> 28 == 5 && loops.count(label)) {
          if (!count) { round = int64_t(loops[label].second); break; }
          if (turns[p]++ < count) p = loops[label].first; else turns.erase(p);
        }
      }
      if (phrases.empty()) continue;

      Bank bank;
      bank.where = file, bank.place = version, bank.rate = 32000;
      std::map<std::tuple<size_t, int, int>, int> programs;  // (instrument, envelope, cents) -> ours
      std::map<size_t, int> waves;
      int missing = 0;
      // An instrument as our player wants it. `key`: what it is tuned to, in cents.
      auto programFor = [&](int patch, int cents) -> int {
        // (Four digits: the group of banks, the envelope, the bank and the instrument in it.)
        const auto b = here.find((patch >> 12 & 7) << 4 | (patch >> 4 & 15));
        const int preset = patch >> 8 & 3;
        if (b == here.end()) return -1;
        const size_t in = b->second, slot = u16(d + in + 0x12 + size_t(patch & 15) * 2);
        if (!slot || in + slot + 0x30 > size) return -1;
        const size_t at = in + slot;
        auto [found, fresh] = programs.try_emplace(std::tuple{at, preset, cents}, int(programs.size()));
        if (!fresh || found->second > 255) return found->second > 255 ? -1 : found->second;
        auto [w, unheard] = waves.try_emplace(at, int(bank.waves.size()));
        if (unheard) {
          Wave s;
          s.at = uint32_t(in + be32(d + at)), s.length = be32(d + at + 4), s.plain = d[at + 0x24] != 0;
          s.loopStart = be32(d + at + 0x0C), s.loopEnd = be32(d + at + 0x10);
          s.loops = be32(d + at + 0x14) != 0 && s.loopEnd > s.loopStart;
          const size_t book = in + be32(d + at + 0x18), bytes = u16(d + at + 0x1C);
          s.predictors = int(bytes / 32);
          if (s.at + size_t(s.length) > size || (!s.plain && (s.predictors < 1 || s.predictors > 16 || book + bytes > size))) s.length = 0;
          else if (!s.plain) for (size_t i = 0; i < bytes / 2; ++i) s.book.push_back(s16(d + book + i * 2));
          bank.waves.push_back(std::move(s));
        }
        Sound sound;
        sound.wave = w->second;
        const double pitch = be32(d + at + 0x20) ? 1200 * std::log2(double(be32(d + at + 0x20)) / 32000) : 0;
        const double real = 2400 + u16(d + at + 0x1E) - pitch - cents;
        sound.keyBase = int(std::lround(real / 100)), sound.detune = int(std::lround(sound.keyBase * 100 - real));
        // Its envelope: the way up to the highest level, then on to the last; and how it dies away once let go.
        sound.attack = 0, sound.decay = -1, sound.release = 50000;
        const size_t shapes = in + be32(d + at + 0x2C);
        if (be32(d + at + 0x2C) && shapes + 4 < size && d[shapes] > 0) {
          const size_t shape = shapes + 4 + size_t(preset < d[shapes] ? preset : 0) * 4;
          auto steps = [&](size_t p) {
            std::vector<std::pair<double, int>> out;
            for (; p + 2 <= size && out.size() < 24 && d[p] < 0x80; p += 2) out.emplace_back(d[p] < times.size() ? times[d[p]] : 0, d[p + 1]);
            return out;
          };
          const auto press = steps(shapes + u16(d + shape)), leave = steps(shapes + u16(d + shape + 2));
          if (!press.empty()) {
            size_t peak = 0;
            for (size_t i = 1; i < press.size(); ++i) if (press[i].second > press[peak].second) peak = i;
            double up = 0, down = 0;
            for (size_t i = 0; i < press.size(); ++i) (i <= peak ? up : down) += press[i].first;
            sound.attack = int32_t(std::min(up, 1e9)), sound.attackLevel = paperLevel(press[peak].second / 127.0);
            sound.decayLevel = paperLevel(press.back().second / 127.0);
            if (peak + 1 < press.size() && press.back().second != press[peak].second) sound.decay = int32_t(std::min(down, 1e9));
          }
          double gone = 0;
          for (const auto& [time, level] : leave) { gone += time; if (!level) break; }
          if (!leave.empty()) sound.release = int32_t(std::min(gone, 2e7));
        }
        Instrument one;
        one.bendRange = 2400;
        one.sounds.push_back(int(bank.sounds.size()));
        bank.sounds.push_back(sound), bank.instruments.push_back(std::move(one));
        return found->second;
      };

      Sequence q;
      q.where = file, q.division = 48;
      std::array<PaperTrack, 16> state;
      std::array<std::vector<Event>, 16> out;
      double master = 1;
      int shift = 0, notes = 0, beats = 0;
      uint32_t start = 0, back = 0;
      for (size_t n = 0; n < phrases.size(); ++n) {
        const size_t phrase = phrases[n];
        if (phrase + 64 > end || start > (1u << 22)) break;
        if (int64_t(n) == round) {
          back = start;
          for (PaperTrack& t : state) t.program = t.volume = t.side = t.wet = -1, t.bend = -1;
        }
        std::vector<std::pair<uint32_t, double>> levels{{0, master}};  // the first track speaks for all of them
        std::vector<std::pair<uint32_t, int>> shifts{{0, shift}};
        uint32_t lasts = 0;
        for (int i = 0; i < 16; ++i) {
          const uint32_t info = be32(d + phrase + size_t(i) * 4);
          if (!(info >> 16)) continue;
          PaperTrack& t = state[size_t(i)];
          std::vector<Event>& to = out[size_t(i)];
          const bool drum = info & 0x80;
          size_t p = phrase + (info >> 16), level = 0, kept = 0, call = 0;
          int detour = 0;
          uint32_t tick = 0;
          bool ended = false;
          auto next = [&]() -> int {
            if (p >= end) { ended = true; return 0; }
            const int v = d[p++];
            if (detour && !--detour) p = kept;
            return v;
          };
          auto put = [&](Event::Kind kind, int a, int b, uint32_t value, uint32_t when) {
            Event e;
            e.tick = start + when, e.kind = kind, e.channel = uint8_t(i), e.a = uint8_t(a), e.b = uint8_t(b), e.value = value;
            to.push_back(e);
          };
          auto loud = [&](double own, uint32_t when) {
            while (level + 1 < levels.size() && levels[level + 1].first <= when) ++level;
            t.last = own;
            const int v = paperLevel(own * t.allAt(start + when) * levels[level].second);
            if (v != t.volume) put(Event::Control, 7, v, 0, when), t.volume = v;
          };
          auto bent = [&](uint32_t when) {
            const int v = std::clamp(8192 + int(std::lround(t.tune * 8192 / 2400.0)), 0, 16383);
            if (v != t.bend) put(Event::Bend, 0, 0, uint32_t(v), when), t.bend = v;
          };
          for (int steps = 0; steps < 100000 && !ended; ++steps) {
            const int c = next();
            if (c == 0) {
              if (!call) break;
              p = call, call = 0;
              continue;
            }
            if (c < 0x80) {
              const uint32_t wait = c < 0x78 ? uint32_t(c) : uint32_t((c & 7) << 8) + uint32_t(next()) + 0x78;
              // (The volume changes while this track waits.)
              if (t.volume >= 0) {
                std::set<uint32_t> changes;
                for (const auto& [when, value] : levels) if (when > tick && when <= tick + wait) changes.insert(when);
                for (uint32_t k = 4; k <= wait + 4 && start + tick + k <= t.since + t.during + 4; k += 4) changes.insert(tick + std::min(k, wait));
                for (uint32_t when : changes) loud(t.last, when);
              }
              tick += wait;
              continue;
            }
            if (c < 0xD4) {
              const int v = next();
              int length = next();
              if (length >= 0xC0) length = ((length & 0x3F) << 8) + next() + 0xC0;
              int patch = t.patch, key = (c & 0x7F) + t.coarse + 24, cents = t.fine, pan = t.pan, echo = t.echo;
              double own = t.sub;
              if (drum) {
                const int k = c & 0x7F;
                const size_t e = k < 72 ? drums ? drums + size_t(k) * 12 : 0 : k - 72 < drumCount ? songDrums + size_t(k - 72) * 12 : 0;
                if (!e || e + 12 > size) { ++missing; continue; }
                patch = u16(d + e), key = u16(d + e + 2) / 100 + 24, cents = u16(d + e + 2) % 100, own = t.sub * d[e + 4] / 127.0, pan = d[e + 5], echo = d[e + 6];
              }
              for (const auto& [when, value] : shifts) if (when <= tick) shift = value;
              if (!drum) key += shift;
              const int program = patch < 0 ? -1 : programFor(patch, cents);
              if (program < 0) { ++missing; continue; }
              if (program != t.program) put(Event::Program, program, 0, 0, tick), t.program = program;
              loud(own, tick);
              if (pan != t.side) put(Event::Control, 10, std::clamp(pan, 0, 127), 0, tick), t.side = pan;
              if (echo != t.wet) put(Event::Control, 91, std::clamp(echo, 0, 127), 0, tick), t.wet = echo;
              bent(tick);
              if (v > 0 && length > 0) put(Event::Note, std::clamp(key, 0, 127), std::max(1, paperLevel(v / 127.0)), uint32_t(length), tick), ++notes;
              continue;
            }
            if (c < 0xE0) { ended = true; break; }
            static const uint8_t kArgs[32] = {2, 1, 1, 1, 4, 3, 2, 0, 2, 1, 1, 1, 1, 1, 1, 2, 3, 1, 1, 0, 2, 1, 3, 1, 0, 0, 0, 0, 3, 3, 3, 3};
            int a[4] = {};
            for (int k = 0; k < kArgs[c - 0xE0]; ++k) a[k] = next();
            const int pair = a[0] << 8 | a[1];
            auto tempo = [&](int rate, uint32_t when) { if (rate > 0) put(Event::Tempo, 0, 0, uint32_t(60000000 / rate), when); };
            switch (c) {
              case 0xE0: tempo(pair, tick), beats = pair; break;
              case 0xE4: {
                const int goal = a[2] << 8 | a[3], from = beats ? beats : goal;
                for (int k = 6; k < pair; k += 6) tempo(from + (goal - from) * k / pair, tick + uint32_t(k));
                tempo(goal, tick + uint32_t(pair)), beats = goal;
                break;
              }
              case 0xE1: if (!i) levels.emplace_back(tick, a[0] / 127.0); break;
              case 0xE5:
                if (!i) {
                  const double from = levels.back().second;
                  for (int k = 6; k < pair; k += 6) levels.emplace_back(tick + uint32_t(k), from + (a[2] / 127.0 - from) * k / pair);
                  levels.emplace_back(tick + uint32_t(pair), a[2] / 127.0);
                }
                break;
              case 0xE2: if (!i) shifts.emplace_back(tick, int8_t(a[0])); break;
              case 0xE8: t.own = t.patch = pair; break;
              case 0xF5: {
                const size_t e = a[0] < 0x80 ? a[0] < voiceCount ? voices + size_t(a[0]) * 8 : 0 : shared && a[0] < 0x90 ? shared + size_t(a[0] - 0x80) * 8 : 0;
                if (!e || e + 8 > size) break;
                t.patch = t.own >= 0 ? t.own : u16(d + e);
                t.sub = d[e + 2] / 127.0, t.pan = d[e + 3], t.echo = d[e + 4], t.coarse = int8_t(d[e + 5]), t.fine = int8_t(d[e + 6]);
                break;
              }
              case 0xE9: t.sub = a[0] / 127.0; if (t.volume >= 0 && !drum) loud(t.sub, tick); break;
              case 0xEA: t.pan = a[0]; break;
              case 0xEB: t.echo = a[0]; break;
              case 0xEC: t.all = a[0] / 127.0, t.during = 0; if (t.volume >= 0) loud(t.last, tick); break;
              case 0xED: t.coarse = int8_t(a[0]); break;
              case 0xEE: t.fine = int8_t(a[0]); break;
              case 0xEF: t.tune = int16_t(pair); bent(tick); break;
              case 0xF6: t.from = t.allAt(start + tick), t.all = a[2] / 127.0, t.since = start + tick, t.during = uint32_t(pair); break;
              case 0xFC: {
                // One of several stretches, by what goes on in the game: the first of them.
                const size_t e = file + size_t(pair);
                if (!a[2] || e + 3 > end) break;
                call = p, p = file + u16(d + e);
                break;
              }
              case 0xFE: kept = p, detour = a[2], p = file + size_t(pair); break;
              default: break;
            }
          }
          if (!lasts || i == 0) lasts = i == 0 ? tick : std::max(lasts, tick);
          else if (!(be32(d + phrase) >> 16)) lasts = std::max(lasts, tick);
        }
        master = levels.back().second, shift = shifts.back().second;
        start += lasts;
      }
      if (notes < 8 || !start) continue;
      for (int i = 0; i < 16; ++i) {
        std::vector<Event>& to = out[size_t(i)];
        std::stable_sort(to.begin(), to.end(), [](const Event& a, const Event& b) { return a.tick < b.tick; });
        if (round >= 0) {
          size_t first = 0;
          while (first < to.size() && to[first].tick < back) ++first;
          // (Whatever sounds past the end belongs to the next turn.)
          while (!to.empty() && to.back().tick >= start) to.pop_back();
          Event j;
          j.tick = start, j.kind = Event::Jump, j.channel = uint8_t(i), j.value = uint32_t(first), j.round = start - back, j.left = 255;
          if (first < to.size()) to.push_back(j);
        }
        Event last;
        last.tick = to.empty() ? 0 : std::max(start, to.back().tick);
        to.push_back(last);
        q.tracks.push_back(std::move(to));
      }
      if (std::getenv("N64DEBUG")) std::fprintf(stderr, "paper file %zu.%d: %zu phrases, %d notes, %d without an instrument, %zu programs, ends %u back %u\n", f, version, phrases.size(), notes, missing, programs.size(), start, back);
      q.noteCount = notes, q.bank = int(rom.banks.size());
      rom.banks.push_back(std::move(bank));
      N64Song song;
      song.number = int(f) * 4 + version + 1;
      song.title = "Song " + std::to_string(rom.songs.size() + 1);
      song.sequence = int(rom.sequences.size());
      rom.songs.push_back(song);
      rom.sequences.push_back(std::move(q));
    }
  }
  if (rom.songs.empty()) return;
  rom.trackChannels = rom.libmus = true;
  rom.way = "paper";
  rom.echo = echoOf(rom);
}
