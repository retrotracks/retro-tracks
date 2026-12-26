// HeartBeat's PlayStation 1 songs (Dragon Quest VII, called Dragon Warrior VII in America, and IV): a song as Sony's "SEQ"
// has it, behind a head that names up to four banks by number, and banks of their own. What the controllers do and how
// loudness, place and the wavering pitch are reckoned was read from the driver on Dragon Warrior VII's disc. Included by
// ps2_music.cpp.
//
// The head, 60 bytes: how long the song is, its number, whether it is an effect, how loud it is, then for each of the four banks how long its sounds and its
// instruments are, its number and a print. Behind it the song, then the sounds and instruments of the banks that are there
// (a bank kept elsewhere is only named).

bool heartHead(const uint8_t* d, HeartHead& head) {
  const auto word = [&](size_t at) { return uint32_t(d[at] | d[at + 1] << 8 | d[at + 2] << 16 | uint32_t(d[at + 3]) << 24); };
  head = {};
  head.song = word(0), head.number = d[4] | d[5] << 8, head.effect = d[7] != 0, head.volume = d[8] && d[8] < 128 ? d[8] : 127;
  if (head.song > 0x40000 || head.song & 3) return false;
  int64_t at = 60 + head.song;
  bool any = false;
  for (int i = 0; i < 4; ++i) {
    HeartHead::Bank& b = head.banks[i];
    const uint32_t sounds = word(12 + size_t(i) * 12), tones = word(16 + size_t(i) * 12);
    b.number = d[20 + i * 12] | d[21 + i * 12] << 8;
    if (sounds > 0x80000 || (sounds & 15) || tones > 0x10000 || (tones & 3) || (sounds > 0) != (tones > 0)) return false;
    if (sounds && b.number == 0xFFFF) return false;
    any |= b.number != 0xFFFF;
    b.sounds = sounds, b.tones = tones, b.at = at, at += int64_t(sounds) + tones;
  }
  head.size = at;
  return any && (head.song >= 32 || head.size > 60);
}

// The instruments of a bank: how many programs and tones, loudness and place, then 36 bytes for each program (its tones,
// loudness, place) and 20 for each tone.
bool heartTones(const std::vector<uint8_t>& d) { return d.size() > 64 && !d[0] && d[1] >= 1 && d[1] <= 128 && d[2] >= 1 && d.size() == 8 + size_t(d[1]) * 36 + size_t(d[2]) * 20; }

std::shared_ptr<Ps2Score> heartScore(const std::vector<uint8_t>& d, int volume, const std::vector<HeartBank>& banks) {
  if (d.size() < 32 || std::memcmp(d.data(), "qQES", 4) != 0) return nullptr;
  auto score = std::make_shared<Ps2Score>();
  Ps2Score& s = *score;
  s.division = int(big(d, 8, 2));
  uint32_t micro = big(d, 10, 3);
  if (s.division < 24 || s.division > 1920 || micro < 20000 || micro > 6000000) return nullptr;
  s.instruments.assign(4 * 128, {});
  for (const HeartBank& bank : banks) {
    if (bank.slot < 0 || bank.slot > 3 || !heartTones(bank.tones)) continue;
    const std::vector<uint8_t>& b = bank.tones;
    const int programs = b[1], tones = b[2];
    const uint32_t base = uint32_t(s.body.size());
    const double master = b[4] / 127.0;
    for (int p = 0; p < programs; ++p) {
      const size_t at = 8 + size_t(p) * 36;
      for (int i = 0; i < 16; ++i) {
        const int n = u16(b, at + size_t(i) * 2);
        if (n >= tones) continue;
        const uint8_t* t = &b[8 + size_t(programs) * 36 + size_t(n) * 20];
        Tone tone;
        tone.sound = base + uint32_t(t[0] | t[1] << 8 | t[2] << 16);
        tone.adsr1 = uint16_t(t[4] | t[5] << 8), tone.adsr2 = uint16_t(t[6] | t[7] << 8);
        tone.volume = float(t[9] / 127.0 * b[at + 32] / 127.0 * master);
        tone.pan = t[10] & 127, tone.panAlso = b[at + 33] & 127;
        tone.root = t[11] - std::min<int>(t[12], 127) / 128.0 - 12 * std::log2(44100.0 / kRate);
        tone.bendDown = t[13] & 127, tone.bendUp = t[14] & 127;
        tone.keyLow = t[15] & 127, tone.keyHigh = t[16] ? t[16] & 127 : 127;
        tone.echo = t[17] & 4 ? 2 : 0;
        if (tone.sound < base + bank.sounds.size() && tone.keyLow <= tone.keyHigh) s.instruments[size_t(bank.slot) * 128 + size_t(p)].push_back(tone);
      }
    }
    s.body.insert(s.body.end(), bank.sounds.begin(), bank.sounds.end());
  }
  if (s.body.empty()) return nullptr;
  s.volume = std::clamp(volume, 1, 127) / 127.0;
  s.law = 'h', s.chip = 44100, s.echoKind = 5, s.echoDepth = 40;

  struct State { int bank = 0, program = 0, slide = 0, key = -1, rate = 0, far = 0, wavering = 0, much = 64; };
  std::array<State, 16> channels{};
  uint32_t tick = 0, lastNote = 0;
  // (The driver counts on 240 steps a second; the timer it sets gives 243.9.)
  constexpr double kFast = 4233600.0 / 17361 / 240;
  double beats = 60000000.0 / micro * kFast;
  const auto put = [&](Event::Kind kind, int channel, double value, int a = 0, int b = 0, uint32_t over = 0) {
    Event e;
    e.tick = tick, e.kind = kind, e.channel = uint8_t(channel), e.a = uint8_t(a), e.b = uint8_t(b), e.value = value, e.over = over;
    s.events.push_back(e);
  };
  put(Event::Tempo, 0, beats);
  for (int c = 0; c < 16; ++c) put(Event::Volume, c, 127);
  size_t p = 16;
  int status = 0, notes = 0;
  bool over = false, counting = false;
  struct Loop { size_t at; uint32_t tick; int left; };
  std::vector<Loop> loops;
  int64_t loopFrom = -1, loopTo = -1;
  for (size_t most = 600000; most > 0 && !over; --most) {
    // (The end has no wait before it.)
    if (p + 2 < d.size() && d[p] == 0xFF && d[p + 1] == 0x2F && d[p + 2] == 0) break;
    uint32_t wait = 0;
    for (int i = 0; i < 4 && p < d.size(); ++i) {
      const int b = d[p++];
      wait = wait << 7 | uint32_t(b & 127);
      if (!(b & 128)) break;
    }
    if (p >= d.size()) break;
    tick += wait;
    if (d[p] & 128) status = d[p++];
    if (!status) return nullptr;
    const int channel = status & 15;
    State& c = channels[size_t(channel)];
    const auto next = [&]() -> int { return p < d.size() ? d[p++] : 0; };
    switch (status & 0xF0) {
      case 0x80: { const int key = next(); next(); put(Event::Off, channel, 0, key & 127); break; }
      case 0x90: {
        const int key = next(), strength = next();
        if ((key | strength) & 128) return nullptr;
        if (!strength) { put(Event::Off, channel, 0, key); break; }
        // (A slide from the key before takes 128 less so many pictures.)
        if (c.slide && c.key >= 0 && c.key != key) put(Event::Glide, channel, c.key - key, 0, 0, uint32_t((128 - c.slide) / 60.96 * beats / 60 * s.division));
        c.key = key;
        put(Event::Note, channel, 0, key, strength), ++notes, lastNote = tick;
        break;
      }
      case 0xA0: next(), next(); break;
      case 0xB0: {
        const int control = next(), value = next();
        if ((control | value) & 128) return nullptr;
        const auto shape = [&](int which, int v) { put(Event::Shape, channel, v, 0, which); };
        const auto waver = [&] {
          put(Event::Sway, channel, c.wavering && c.rate ? (128 - c.rate) / 8 + 1 : 0);
          put(Event::SwayDepth, channel, c.far * c.much / 4096.0);
        };
        switch (control) {
          case 32: c.bank = value & 3; break;
          case 7: put(Event::Volume, channel, value); break;
          case 2: case 11: put(Event::Expression, channel, value); break;
          case 10: put(Event::Pan, channel, value); break;
          case 64: put(Event::Pedal, channel, value >= 64); break;
          case 5: c.slide = value; break;
          case 91: put(Event::Echo, channel, value > 0); break;
          case 73: shape(0, 127 - value); break;
          case 75: shape(1, 15 - (value & 15)); break;
          case 79: shape(2, value & 15); break;
          case 71: shape(3, 127 - value); break;
          case 74: shape(3, 127 - value), shape(6, 0); break;
          case 72: shape(4, 31 - (value & 31)); break;
          case 1: c.much = value, waver(); break;
          case 76: c.rate = value, waver(); break;
          case 77: c.far = value, waver(); break;
          case 78: c.wavering = value, waver(); break;
          case 6: if (counting) loops.back().left = value, counting = false; break;
          case 99:
            if (value == 20) {
              if (loops.size() < 8) loops.push_back({p, tick, 0}), counting = true;
            } else if (value == 30 && !loops.empty()) {
              Loop& loop = loops.back();
              counting = false;
              if (loop.left == 0 || loop.left >= 127) {
                if (tick > loop.tick) loopFrom = loop.tick, loopTo = tick, over = true;
                loops.pop_back();
              } else if (--loop.left > 0) {
                p = loop.at, loop.tick = tick;
              } else {
                loops.pop_back();
              }
            }
            break;
          default: break;
        }
        break;
      }
      case 0xC0: c.program = next() & 127, put(Event::Program, channel, c.bank * 128 + c.program); break;
      case 0xD0: next(); break;
      case 0xE0: { const int low = next(), high = next(); put(Event::Bend, channel, ((low & 127) + (high & 127) * 128 - 8192) / 8192.0); break; }
      case 0xF0: {
        if (status != 0xFF) return nullptr;
        const int kind = next(), size = next();
        if (kind == 0x2F) { over = true; break; }
        if (kind == 0x51 && size == 3 && p + 3 <= d.size()) if (const uint32_t m = big(d, p, 3); m) beats = 60000000.0 / m * kFast, put(Event::Tempo, 0, beats);
        p += size_t(size);
        break;
      }
      default: return nullptr;
    }
  }
  if (notes < 2) return nullptr;
  s.end = tick, s.loopStart = loopFrom, s.loopEnd = loopTo;
  s.finish();
  return score;
}
