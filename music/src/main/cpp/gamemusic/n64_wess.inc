// Midway's songs (Williams Entertainment Sound System: Doom 64, Quake, Mortal Kombat Trilogy, Rampage, Robotron 64, NBA
// Hangtime…; included in n64_music.cpp). Two files: "SN64", the instruments, and "SSEQ", the sequences. The samples lie
// open elsewhere in the cartridge (found as for Nintendo's standard banks).
//
//   SN64: 0x20 bytes, then counts and sizes of three lists, each at an 8-byte boundary: patches (how many voices, the first),
//   voices (20 bytes) and waves (24 bytes: place, length, 0, tuning in cents, loop). Then the loops and the samples' books.
//   SSEQ: 0x20 bytes, then 16 bytes a sequence (how many tracks, length, place). A track has a head of 20 bytes, its labels,
//   and commands behind a wait each (as in a MIDI file). Numbers in commands and voices are low byte first.

struct WessVoice { int volume, pan, base, fine, low, high, down, up, wave, attack, decay, release, attackLevel, decayLevel; };

bool wessBank(const N64Rom& rom, size_t s, Bank& bank) {
  const uint8_t* d = rom.at(0);
  const size_t size = rom.size();
  auto le = [&](size_t o) { return d[o] | d[o + 1] << 8; };
  if (s + 0x38 > size) return false;
  const int patches = u16(d + s + 0x24), patchSize = u16(d + s + 0x26), voices = u16(d + s + 0x28), voiceSize = u16(d + s + 0x2A), waves = u16(d + s + 0x2C), waveSize = u16(d + s + 0x2E);
  if (patchSize != 4 || voiceSize != 20 || waveSize != 24 || !patches || !voices || !waves) return false;
  auto even = [](size_t o) { return (o + 7) & ~size_t(7); };
  const size_t patchAt = s + 0x38, voiceAt = even(patchAt + size_t(patches) * 4 - s) + s, waveAt = even(voiceAt + size_t(voices) * 20 - s) + s, rest = even(waveAt + size_t(waves) * 24 - s) + s;
  if (rest + 8 > size) return false;
  // Loops (44 bytes: from, to, how often, the state there), then a book for each sample.
  const int loops = u16(d + rest + 4), books = u16(d + rest + 6);
  const size_t loopAt = rest + 8;
  if (loopAt + size_t(loops) * 44 + 8 > size) return false;
  size_t bookAt = loopAt + size_t(loops) * 44;
  while (bookAt + 8 < size && bookAt < loopAt + size_t(loops) * 44 + 0x100 && !(be32(d + bookAt) == 2 && be32(d + bookAt + 4) >= 1 && be32(d + bookAt + 4) <= 8)) bookAt += 4;
  std::vector<size_t> bookOf;
  for (int i = 0; i < books && bookAt + 8 <= size; ++i) {
    if (be32(d + bookAt) != 2 || be32(d + bookAt + 4) < 1 || be32(d + bookAt + 4) > 8 || bookAt + 8 + size_t(be32(d + bookAt + 4)) * 32 > size) break;
    bookOf.push_back(bookAt), bookAt += 8 + 256;
  }
  if (std::getenv("N64DEBUG")) std::fprintf(stderr, "wess %zx: %d patches %d voices %d waves %d loops %zu of %d books at %zx\n", s, patches, voices, waves, loops, bookOf.size(), books, bookOf.empty() ? 0 : bookOf[0]);
  if (int(bookOf.size()) < books / 2) return false;
  bank.where = s, bank.rate = 22050;
  std::vector<int> tuning;
  int packed = 0;
  for (int i = 0; i < waves; ++i) {
    const uint8_t* w = d + waveAt + size_t(i) * 24;
    Wave v;
    v.at = be32(w), v.length = be32(w + 4);
    tuning.push_back(int32_t(be32(w + 12)));
    const uint32_t loop = be32(w + 16);
    if (size_t(packed) < bookOf.size()) {
      const uint8_t* b = d + bookOf[size_t(packed++)];
      v.order = 2, v.predictors = int(be32(b + 4));
      for (int k = 0; k < 16 * v.predictors; ++k) v.book.push_back(s16(b + 8 + k * 2));
    } else {
      v.length = 0;
    }
    if (loop < uint32_t(loops)) {
      const uint8_t* l = d + loopAt + size_t(loop) * 44;
      v.loopStart = be32(l), v.loopEnd = be32(l + 4), v.loops = v.loopEnd > v.loopStart;
    }
    if (v.length > (8u << 20)) v.length = 0;
    bank.waves.push_back(std::move(v));
  }
  for (int i = 0; i < voices; ++i) {
    const size_t o = voiceAt + size_t(i) * 20;
    // 0 priority, 1 volume, 2 pan, 3 echo, 4 base note, 5 its cents, 6-7 keys, 8-9 bend, 10 wave, 12 attack, 14 decay, 16 release (ms), 18-19 levels
    Sound sound;
    const int wave = u16(d + o + 10);
    sound.wave = wave < waves && bank.waves[size_t(wave)].length ? wave : 0;
    sound.volume = d[o + 1], sound.pan = 64;
    sound.keyMin = d[o + 6], sound.keyMax = d[o + 7];
    const double real = d[o + 4] + int8_t(d[o + 5]) / 100.0 - (wave < waves ? tuning[size_t(wave)] : 0) / 100.0;
    sound.keyBase = int(std::lround(real)), sound.detune = int(std::lround((sound.keyBase - real) * 100));
    sound.velocityMin = 0, sound.velocityMax = 127;
    sound.attack = le(o + 12) * 1000, sound.decay = le(o + 14) * 1000, sound.release = std::max(1, le(o + 16)) * 1000;
    sound.attackLevel = std::min<int>(127, d[o + 18]), sound.decayLevel = std::min<int>(127, d[o + 19]);
    bank.sounds.push_back(sound);
  }
  for (int i = 0; i < patches; ++i) {
    const uint8_t* p = d + patchAt + size_t(i) * 4;
    Instrument in;
    in.volume = 127, in.pan = 64, in.bendRange = 200;
    for (int k = 0; k < p[0]; ++k) if (const int v = u16(p + 2) + k; v < voices) in.sounds.push_back(v);
    if (!in.sounds.empty()) in.bendRange = int16_t(std::max<int>(1, d[voiceAt + size_t(in.sounds[0]) * 20 + 9]) * 100);
    bank.instruments.push_back(in);
  }
  return !bank.sounds.empty();
}

bool wessTrack(const uint8_t* d, size_t size, size_t head, int channel, Sequence& q, size_t& next, std::map<int, int>& used) {
  if (head + 20 > size) return false;
  const uint8_t* h = d + head;
  const int labels = u16(h + 14), tempo = u16(h + 12);
  const uint32_t bytes = be32(h + 16);
  const size_t first = head + 20, data = first + size_t(labels) * 4;
  if (labels > 4096 || bytes > (1u << 20) || data + bytes > size) return false;
  next = data + bytes;
  const size_t stop = next;
  next = (next + 3) & ~size_t(3);
  std::vector<Event> out;
  uint32_t tick = 0;
  auto put = [&](Event::Kind kind, int a, int b, uint32_t value) {
    Event e;
    e.tick = tick, e.kind = kind, e.channel = uint8_t(channel), e.a = uint8_t(a), e.b = uint8_t(b), e.value = value;
    out.push_back(e);
  };
  if (channel == 0 && tempo) put(Event::Tempo, 0, 0, uint32_t(60000000 / tempo));
  // (Hangtime has over a thousand patches: a song's own are numbered as they turn up.)
  auto program = [&](int patch) { return used.try_emplace(patch, int(used.size())).first->second & 0xFF; };
  put(Event::Program, program(u16(h + 2)), 0, 0);
  put(Event::Control, 7, h[6], 0), put(Event::Control, 10, h[7], 0), put(Event::Control, 91, h[1], 0);
  std::map<int, size_t> open;            // notes that sound: where each began in `out`
  std::map<size_t, std::pair<size_t, uint32_t>> passed;  // places in the data: the event and tick they were first reached at
  std::vector<size_t> returns;
  uint8_t boxes[256];
  std::memset(boxes, 0, sizeof boxes);
  auto label = [&](int n) -> size_t { return n < labels ? data + be32(d + first + size_t(n) * 4) : 0; };
  auto end = [&](int note) {
    if (const auto it = open.find(note); it != open.end()) out[it->second].value = std::max<uint32_t>(1, tick - out[it->second].tick), open.erase(it);
  };
  bool looped = false, direct = false;
  size_t p = data;
  for (int steps = 0; steps < 60000 && p < stop; ++steps) {
    uint32_t wait = 0;
    // (A jump goes to a command, past the wait in front of it.)
    for (int k = 0; !direct && k < 4 && p < stop; ++k) { wait = wait << 7 | (d[p] & 127); if (!(d[p++] & 128)) break; }
    if (p >= stop) break;
    tick += wait, direct = false;
    passed.try_emplace(p, out.size(), tick);
    const int c = d[p];
    static const uint8_t kLength[36] = {0, 0, 0, 0, 0, 0, 0, 3, 2, 3, 2, 2, 2, 2, 2, 2, 2, 3, 2, 4, 4, 4, 2, 2, 3, 3, 3, 3, 1, 1, 3, 3, 3, 1, 1, 1};
    if (c >= 36 || !kLength[c] || p + kLength[c] > stop) return false;
    const uint8_t* a = d + p + 1;
    p += kLength[c];
    const int number = kLength[c] >= 3 ? a[0] | a[1] << 8 : 0;
    size_t jump = 0;
    switch (c) {
      case 7: put(Event::Program, program(number), 0, 0); break;
      case 9: put(Event::Bend, 0, 0, uint32_t(std::clamp(8192 + int(int16_t(number)), 0, 16383))); break;
      case 11: put(Event::Control, 1, a[0], 0); break;
      case 12: put(Event::Control, 7, a[0], 0); break;
      case 13: put(Event::Control, 10, a[0], 0); break;
      case 14: put(Event::Control, 64, a[0], 0); break;
      case 15: put(Event::Control, 91, a[0], 0); break;
      case 17: end(a[0]); if (a[1]) open[a[0]] = out.size(), put(Event::Note, a[0], a[1] & 127, 1), ++q.noteCount; break;
      case 18: end(a[0]); break;
      case 21: if (uint8_t& left = boxes[a[0]]; left) { if (left != 255) --left; jump = label(a[1] | a[2] << 8); } break;
      case 24: boxes[a[0]] = a[1]; break;
      case 25: case 30: if (number) put(Event::Tempo, 0, 0, uint32_t(60000000 / number)); break;
      case 31: if (returns.size() < 16) returns.push_back(p), jump = label(number); break;
      case 33: if (!returns.empty()) p = returns.back(), returns.pop_back(); break;
      case 20: case 32: {
        const size_t to = label(c == 20 ? a[1] | a[2] << 8 : number);
        if (const auto was = passed.find(to); was != passed.end() && was->second.second < tick) {
          // Round for ever from there.
          while (!open.empty()) end(open.begin()->first);
          put(Event::Jump, 0, 0, uint32_t(was->second.first)), out.back().round = tick - was->second.second, out.back().left = 255;
          looped = true;
        }
        jump = to;
        break;
      }
      default: break;
    }
    if (looped || c == 27 || c == 29 || c == 34) break;
    if (jump) { if (jump < data || jump >= stop) break; p = jump, direct = true; }
    if (tick > (1u << 24)) return false;
  }
  while (!open.empty()) end(open.begin()->first);
  Event last;
  last.tick = tick;
  out.push_back(last);
  q.tracks.push_back(std::move(out));
  return true;
}

void wess(N64Rom& rom) {
  const uint8_t* d = rom.at(0);
  const size_t size = rom.size();
  std::vector<size_t> banks, lists;
  for (size_t o = 0x1000; o + 0x40 < size; o += 8) {
    if (d[o] != 'S' || be32(d + o + 4) != 2 || be32(d + o + 8)) continue;
    if (!std::memcmp(d + o, "SN64", 4)) banks.push_back(o);
    if (!std::memcmp(d + o, "SSEQ", 4)) lists.push_back(o);
  }
  if (banks.empty() || lists.empty()) return;
  Bank bank;
  size_t found = 0;
  for (size_t s : banks) { bank = {}; if (wessBank(rom, s, bank)) { found = s; break; } }
  if (!found || !findSamples(rom, bank, {}, true)) return;
  if (std::getenv("N64DEBUG")) std::fprintf(stderr, "wess samples at %zx\n", bank.samplesAt);
  int number = 0;
  for (size_t l : lists) {
    const uint32_t count = be32(d + l + 12);
    if (count < 1 || count > 4096 || l + 0x20 + size_t(count) * 16 > size) continue;
    const size_t base = l + 0x20 + size_t(count) * 16;
    for (uint32_t i = 0; i < count; ++i) {
      ++number;
      const uint8_t* e = d + l + 0x20 + size_t(i) * 16;
      const int tracks = u16(e);
      size_t at = base + be32(e + 8);
      if (tracks < 1 || tracks > 64 || at + 20 > size) continue;
      Sequence q;
      std::map<int, int> used;
      q.where = at, q.division = u16(d + at + 10), q.bank = int(rom.banks.size());
      bool fine = q.division >= 24 && q.division <= 960;
      for (int t = 0; t < tracks && fine && t < int(kMostTracks); ++t) fine = at + 20 <= size && wessTrack(d, size, at, int(q.tracks.size()), q, at, used);
      // (Most are single sounds: one note. Rampage's songs are a few notes too, each a recording of many seconds.)
      double seconds = 0;
      uint32_t beat = 500000;
      for (const auto& track : q.tracks) for (const Event& e : track) {
        if (e.kind == Event::Tempo) beat = e.value;
        else if (e.kind == Event::End || e.kind == Event::Jump) seconds = std::max(seconds, double(e.tick) / q.division * beat / 1e6);
      }
      if (std::getenv("N64DEBUG") && q.noteCount > 3) std::fprintf(stderr, "wess %d: %s, %d tracks, %d notes, %.1f s\n", number, fine ? "fine" : "broken", tracks, q.noteCount, seconds);
      if (!fine || (q.noteCount < 4 && (q.noteCount < 1 || seconds < 6))) continue;
      Bank own;
      own.where = bank.where, own.place = number, own.rate = bank.rate, own.samplesAt = bank.samplesAt;
      own.instruments.resize(std::min<size_t>(256, used.size()));
      std::map<int, int> waves;
      for (const auto& [patch, place] : used) {
        if (place > 255 || patch >= int(bank.instruments.size())) continue;
        Instrument in = bank.instruments[size_t(patch)];
        for (int& s : in.sounds) {
          Sound sound = bank.sounds[size_t(s)];
          const auto [w, fresh] = waves.try_emplace(sound.wave, int(own.waves.size()));
          if (fresh) own.waves.push_back(bank.waves[size_t(sound.wave)]);
          sound.wave = w->second, s = int(own.sounds.size());
          own.sounds.push_back(sound);
        }
        own.instruments[size_t(place)] = std::move(in);
      }
      rom.banks.push_back(std::move(own));
      N64Song song;
      song.number = number;
      song.title = "Song " + std::to_string(number);
      song.sequence = int(rom.sequences.size());
      rom.songs.push_back(song), rom.sequences.push_back(std::move(q));
    }
  }
  if (rom.songs.empty()) return;
  rom.trackChannels = true;
  rom.way = "wess";
  rom.echo = echoOf(rom);
}
