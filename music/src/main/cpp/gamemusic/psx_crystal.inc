// Crystal Dynamics' songs (Legacy of Kain: Soul Reaver on the PlayStation and the Dreamcast, and their older games on the
// PlayStation: Gex: Enter the Gecko, Gex 3, Akuji the Heartless, where the bank is packed and a song is one track, "QESa"): a bank with its instruments and
// a few songs ("DNSa": programs of eight bytes, tones of sixteen, where each sound begins, then the songs, "QSMa") and the
// sounds themselves ("PMSa"). A song has up to sixteen tracks, orders with times in front as in a MIDI file, with loops,
// labels and jumps of its own. The first song of a bank is a script that starts the others and turns their tracks on and
// off as the game gets more exciting; here every song plays with all it has. How loud a note is, and which command is which,
// was read from the program on the PlayStation's disc. Included by ps2_music.cpp.

// Sixteen marks, then for each a byte as it is, or how far back and how many to take again (at least one). It stops at the
// first copy that cannot be: what lies behind a packed bank may be anything.
std::vector<uint8_t> crystalOpened(const std::vector<uint8_t>& d) {
  if (d.size() < 64 || std::memcmp(&d[2], "DNSa", 4) != 0 || d[0] || d[1]) return d;
  std::vector<uint8_t> out;
  out.reserve(d.size() * 2);
  for (size_t p = 0; p + 2 <= d.size() && out.size() < (1u << 20);) {
    uint32_t marks = u16(d, p);
    p += 2;
    for (int i = 0; i < 16; ++i, marks >>= 1) {
      if (!(marks & 1)) {
        if (p >= d.size()) return out;
        out.push_back(d[p++]);
        continue;
      }
      if (p + 2 > d.size()) return out;
      const size_t back = size_t(d[p] & 0xF0) << 4 | d[p + 1], count = size_t(d[p] & 15) + 1;
      p += 2;
      if (!back || back > out.size()) return out;
      for (size_t k = 0; k < count; ++k) out.push_back(out[out.size() - back]);
    }
  }
  return out;
}

bool crystalHead(const std::vector<uint8_t>& d, CrystalHead& h) {
  if (d.size() < 40 || std::memcmp(d.data(), "DNSa", 4) != 0) return false;
  const auto sized = [&](uint32_t start) {
    h.start = start, h.size = h.start + size_t(h.programs) * 8 + size_t(h.tones) * 16 + size_t(h.sounds + h.songs + h.labels) * 4;
    return h.size;
  };
  const uint32_t said = u32(d, 4);
  if (said == 40) {
    h.programs = u32(d, 12), h.tones = u32(d, 16), h.sounds = u32(d, 20), h.songs = u32(d, 24), h.labels = u32(d, 28);
    h.echo = u32(d, 32), h.depth = u32(d, 36);
  } else {
    // (The older ones: how long the head is stands there or does not, but a song must be where the list says.)
    const size_t at = said == 128 ? 11 : 7;
    h.programs = d[at], h.tones = u16(d, at + 1), h.sounds = u16(d, at + 3), h.songs = u16(d, at + 5), h.labels = u16(d, at + 7);
    h.echo = u16(d, at + 9), h.depth = u16(d, at + 11);
  }
  if (!h.programs || h.programs > 256 || !h.tones || h.tones > 1024 || !h.sounds || h.sounds > 1024 || !h.songs || h.songs > 256 || h.labels > 1024) return false;
  if (said == 40 || said == 128) return sized(said) > 0;
  for (uint32_t start = 0x40; start <= 0x60; start += 4) {
    const size_t songs = sized(start) - size_t(h.songs + h.labels) * 4, first = h.size + u32(d, songs);
    if (first + 16 <= d.size() && std::memcmp(&d[first], "QESa", 4) == 0) return true;
  }
  return false;
}

namespace {

struct CrystalOrder {
  int64_t tick = 0;
  int status = 0, a = 0, b = 0, c = 0;  // (0xFF: `a` is the command, `b` its first byte)
  uint32_t value = 0;
};

// A track's orders up to its end.
std::vector<CrystalOrder> crystalTrack(const std::vector<uint8_t>& d, size_t p, size_t end) {
  std::vector<CrystalOrder> out;
  int64_t tick = 0;
  int status = 0;
  while (p < end && out.size() < 200000) {
    uint32_t wait = 0;
    for (int i = 0; i < 4 && p < end; ++i) {
      const int c = d[p++];
      wait = wait << 7 | uint32_t(c & 127);
      if (!(c & 128)) break;
    }
    tick += wait;
    if (p >= end) break;
    if (d[p] & 128) status = d[p++];
    if (!(status & 128)) break;
    CrystalOrder o;
    o.tick = tick, o.status = status;
    if (status == 0xFF) {
      if (p + 2 > end) break;
      o.a = d[p];
      const size_t size = d[p + 1];
      if (p + 2 + size > end) break;
      if (size > 0) o.b = d[p + 2];
      if (size > 1) o.c = d[p + 3];
      for (size_t i = 0; i < size && i < 4; ++i) o.value = o.value << 8 | d[p + 2 + i];
      p += 2 + size;
      out.push_back(o);
      if (o.a == 0x44) break;
      continue;
    }
    const size_t size = (status & 0xF0) == 0xC0 || (status & 0xF0) == 0xD0 ? 1 : 2;
    if (p + size > end) break;
    o.a = d[p] & 127, o.b = size > 1 ? d[p + 1] & 127 : 0;
    p += size;
    out.push_back(o);
  }
  return out;
}

// The same with its loops gone through: what is played once, and from where on it goes round (-1: it does not).
struct CrystalPart {
  std::vector<CrystalOrder> orders;
  int64_t from = -1, to = 0;
  int notes = 0;
};
CrystalPart crystalPlayed(const std::vector<CrystalOrder>& written) {
  CrystalPart part;
  struct Loop { size_t at; int left; int64_t tick; };
  std::vector<Loop> loops;
  std::map<int, size_t> labels;
  std::map<int, std::pair<size_t, int64_t>> passed;
  for (size_t i = 0; i < written.size(); ++i) if (written[i].status == 0xFF && written[i].a == 0x31) labels.emplace(written[i].b, i);
  int64_t shift = 0, tick = 0;  // (when it is played, less when it is written)
  for (size_t i = 0, most = 400000; i < written.size() && most > 0; ++i, --most) {
    CrystalOrder o = written[i];
    tick = o.tick += shift;
    if (o.status != 0xFF) {
      part.notes += (o.status & 0xF0) == 0x90 && o.b > 0;
      part.orders.push_back(o);
      continue;
    }
    if (o.a == 0x44) break;
    if (o.a == 0x31) passed[o.b] = {i, tick};
    else if (o.a == 0x2E) loops.push_back({i, o.b, tick});
    else if (o.a == 0x2F && !loops.empty()) {
      Loop& l = loops.back();
      if (l.left == 0) {
        if (tick > l.tick) { part.from = l.tick; break; }
        loops.pop_back();
      } else if (--l.left > 0) {
        shift += written[i].tick - written[l.at].tick, i = l.at;
      } else {
        loops.pop_back();
      }
    } else if (o.a == 0x32) {
      if (const auto back = passed.find(o.b); back != passed.end()) {
        if (tick > back->second.second) part.from = back->second.second;
        break;
      }
      const auto on = labels.find(o.b);
      if (on == labels.end() || on->second < i) continue;
      shift -= written[on->second].tick - written[i].tick, i = on->second - 1;
    } else {
      part.orders.push_back(o);
    }
  }
  part.to = tick;
  return part;
}

} // namespace

// `plain`: the sounds are ordinary ones of sixteen bits, behind eight bytes that say where they go round and how long they
// are (the Dreamcast's). `print`: the same for a song that stands in several banks
// (every area's bank brings the common songs again, some with an instrument tuned a little otherwise).
std::shared_ptr<Ps2Score> crystalScore(const std::vector<uint8_t>& d, const std::vector<uint8_t>& sounds, int index, bool plain, uint64_t* print) {
  CrystalHead h;
  if (!crystalHead(d, h) || h.size > d.size() || index < 0 || uint32_t(index) >= h.songs) return nullptr;
  const size_t programs = h.start, tones = programs + size_t(h.programs) * 8, places = tones + size_t(h.tones) * 16, songs = places + size_t(h.sounds) * 4;
  size_t end = d.size();
  const size_t at = h.size + u32(d, songs + size_t(index) * 4);
  for (uint32_t i = 0; i < h.songs; ++i) if (const size_t other = h.size + u32(d, songs + size_t(i) * 4); other > at && other < end) end = other;
  if (at + 20 > d.size()) return nullptr;
  const bool one = std::memcmp(&d[at], "QESa", 4) == 0;
  if (!one && std::memcmp(&d[at], "QSMa", 4) != 0) return nullptr;
  const uint32_t beat = u32(d, at + 4), count = one ? 1 : u16(d, at + 12);
  auto score = std::make_shared<Ps2Score>();
  Ps2Score& s = *score;
  s.division = u16(d, at + 8);
  if (!beat || s.division < 1 || !count || count > 32 || at + 16 + size_t(count) * 4 > end) return nullptr;
  std::vector<CrystalPart> parts;
  int64_t start = 0, round = 0, last = 0;
  int notes = 0;
  for (uint32_t t = 0; t < count; ++t) {
    const size_t from = one ? at + 12 : at + u32(d, at + 16 + size_t(t) * 4);
    size_t to = end;
    if (t + 1 < count) to = std::min(to, at + u32(d, at + 16 + size_t(t + 1) * 4));
    if (from >= to) continue;
    CrystalPart part = crystalPlayed(crystalTrack(d, from, to));
    if (!part.notes && t) continue;
    notes += part.notes;
    if (part.notes) {
      if (part.from >= 0) start = std::max(start, part.from), round = std::max(round, part.to - part.from);
      else last = std::max(last, part.to);
    }
    parts.push_back(std::move(part));
  }
  if (notes < 2) return nullptr;
  if (round) {
    // (All that goes round does so together once the longest has: where the shorter ones do not fit into it, a few times it.)
    const int64_t once = round, limit = int64_t(330e6 / beat) * s.division;
    const auto fits = [&](int64_t r) { return std::all_of(parts.begin(), parts.end(), [&](const CrystalPart& p) { return !p.notes || p.from < 0 || r % (p.to - p.from) == 0; }); };
    for (int k = 1; k <= 12 && !fits(round) && once * (k + 1) <= limit; ++k) round = once * (k + 1);
    if (!fits(round)) round = once;
    s.loopStart = start, s.loopEnd = s.end = start + round;
  } else {
    s.end = last;
  }
  if (s.end < 2 || s.end > int64_t(3600e6 / beat) * s.division) return nullptr;

  s.law = 's', s.chip = 44100, s.channels = 16;
  s.echoKind = int(std::min<uint32_t>(h.echo, 9)), s.echoDepth = int(std::min<uint32_t>(h.depth, 32767) * 127 / 32767);
  // (The sounds lie behind a word and their length, or only their length; the older lists say where each is in the sound memory.)
  uint32_t lowest = UINT32_MAX;
  for (uint32_t i = 0; i < h.sounds; ++i) lowest = std::min(lowest, u32(d, places + size_t(i) * 4));
  const uint32_t lead = (sounds.size() >= 4 && std::memcmp(sounds.data(), "PMSa", 4) != 0 ? 4 : 8) - (h.start == 40 ? 0 : lowest);
  uint64_t mark = 1469598103934665603u;
  const auto say = [&](uint64_t v) { mark = (mark ^ v) * 1099511628211u; };
  s.instruments.assign(h.programs, {});
  for (uint32_t i = 0; i < h.programs; ++i) {
    const size_t p = programs + size_t(i) * 8, many = u16(d, p), first = u16(d, p + 2);
    for (size_t k = first; k < first + many && k < h.tones; ++k) {
      const size_t q = tones + k * 16;
      const uint32_t wave = u16(d, q + 14);
      if (wave >= h.sounds) continue;
      Tone t;
      t.sound = lead + u32(d, places + size_t(wave) * 4);
      if (size_t(t.sound) + 16 > sounds.size() && !sounds.empty()) continue;
      const int fine = d[q + 5];
      t.root = d[q + 4] - (fine < 128 ? fine : fine - 256) / 128.0 - 12 * std::log2(44100.0 / kRate);
      t.volume = d[q + 2] / 127.f * (d[p + 4] / 127.f), t.pan = d[q + 3];
      t.keyLow = d[q + 6], t.keyHigh = d[q + 7];
      t.bendUp = t.bendDown = d[q + 9];
      t.adsr1 = uint16_t(u16(d, q + 10)), t.adsr2 = uint16_t(u16(d, q + 12));
      t.echo = d[q + 8] & 4 ? 2 : 0;
      s.instruments[i].push_back(t);
      if (!plain || sounds.empty()) continue;
      const auto [w, fresh] = s.waves.try_emplace(t.sound);
      if (!fresh) continue;
      size_t to = sounds.size();
      for (uint32_t o = 0; o < h.sounds; ++o) if (const size_t other = 8 + size_t(u32(d, places + size_t(o) * 4)); other > t.sound && other < to) to = other;
      const uint32_t goes = u32(sounds, t.sound), all = u32(sounds, t.sound + 4);
      if (all > goes && t.sound + 8 + all <= to) to = t.sound + 8 + all, w->second.loops = true, w->second.loopStart = goes / 2;
      for (size_t b = t.sound + 8; b + 2 <= to; b += 2) w->second.pcm.push_back(int16_t(u16(sounds, b)) / 32768.f);
    }
  }
  if (!plain) s.body = sounds;

  const auto put = [&](int64_t tick, int channel, Event::Kind kind, double value, int a = 0, int b = 0) {
    Event e;
    e.tick = uint32_t(tick), e.kind = kind, e.channel = uint8_t(channel), e.a = uint8_t(a), e.b = uint8_t(b), e.value = value;
    s.events.push_back(e);
  };
  put(0, 0, Event::Tempo, 60e6 / beat);
  for (int c = 0; c < 16; ++c) put(0, c, Event::Volume, 127), put(0, c, Event::Expression, 127), put(0, c, Event::Pan, 64);
  say(uint64_t(s.division)), say(uint64_t(double(s.end) / s.division * beat / 1e6 + 0.5));
  std::array<uint64_t, 16> keys{};  // (by channel and without the times: one bank's copy may be a tick later)
  for (const CrystalPart& part : parts) {
    const auto play = [&](const CrystalOrder& o, int64_t tick) {
      const int c = o.status & 15;
      if (tick > s.end) return;
      switch (o.status & 0xF0) {
        case 0x80: put(tick, c, Event::Off, 0, o.a); break;
        case 0x90:
          if (!o.b) put(tick, c, Event::Off, 0, o.a);
          else if (tick < s.end) put(tick, c, Event::Note, 0, o.a, o.b), keys[size_t(c)] = (keys[size_t(c)] ^ (o.a + 1u)) * 1099511628211u;
          break;
        case 0xB0:
          if (o.a == 7) put(tick, c, Event::Volume, o.b);
          else if (o.a == 10) put(tick, c, Event::Pan, o.b);
          break;
        case 0xC0: put(tick, c, Event::Program, o.a); break;
        case 0xE0: put(tick, c, Event::Bend, (o.a + o.b * 128 - 8192) / 8192.0); break;
        case 0xF0:
          if (o.a == 5 && o.value) put(tick, 0, Event::Tempo, 60e6 / o.value);
          break;
        default: break;
      }
    };
    for (const CrystalOrder& o : part.orders) play(o, o.tick);
    if (part.from < 0 || part.to <= part.from) continue;
    // (A held note ends where its track goes round, or it would be there twice.)
    for (int64_t base = part.to - part.from; part.from + base < s.end; base += part.to - part.from) {
      for (const CrystalOrder& o : part.orders) if (o.tick >= part.from) play(o, o.tick + base);
    }
  }
  for (uint64_t k : keys) say(k);
  if (print) *print = mark;
  s.finish();
  return score;
}
