// PlayStation 1 songs kept as notes, the way Sony's own library has them: "SEQ" (one song) and "SEP" (several in one
// file), with their instruments in a "VAB" (a head of programs and tones, and a body of sounds). Included by ps2_music.cpp:
// the sound chip is nearly the same one. What is known of the formats owes much to VGMTrans and Sony's own manual.

namespace {
uint32_t big(const std::vector<uint8_t>& d, size_t at, int bytes) {
  uint32_t v = 0;
  for (int i = 0; i < bytes; ++i) v = v << 8 | (at + size_t(i) < d.size() ? d[at + size_t(i)] : 0);
  return v;
}
constexpr size_t kPrograms = 0x20, kTones = 0x820;
} // namespace

bool vabHead(const std::vector<uint8_t>& d, VabHead& head) {
  if (d.size() < kPrograms || std::memcmp(d.data(), "pBAV", 4) != 0) return false;
  const uint32_t version = u32(d, 4);
  const int programs = u16(d, 18), tones = u16(d, 20), sounds = u16(d, 22);
  if (version < 1 || version > 32 || programs < 1 || programs > 128 || tones < 1 || tones > 128 * 16 || sounds < 1 || sounds > 254) return false;
  head.size = int64_t(kTones) + programs * 512 + 512;
  head.programs = programs, head.sounds = sounds;
  head.starts.clear(), head.body = 0;
  if (d.size() < size_t(head.size)) return true;  // (only asked how long the head is)
  const size_t table = size_t(head.size) - 512;
  int64_t at = int64_t(u16(d, table)) * 8;
  for (int i = 1; i <= sounds; ++i) {
    head.starts.push_back(uint32_t(at));
    at += int64_t(u16(d, table + size_t(i) * 2)) * 8;
  }
  head.body = at;
  return at >= 32 && at <= (1 << 20);
}

std::vector<uint8_t> squeezedHead(const std::vector<uint8_t>& d) {
  if (d.size() < 48 || d[16] != 0xEE || d[17] != 0xEE) return {};
  const uint32_t body = u32(d, 0), size = u32(d, 4), table = u32(d, 8), most = u32(d, 12);
  const int programs = u16(d, 18), tones = u16(d, 20), sounds = u16(d, 22);
  if (size > d.size() || size > 0x10000 || table >= size || most < 1 || most > 16 || programs < 1 || programs > 128 || tones < 1 || sounds < 1 || sounds > 254) return {};
  if (32 + size_t(programs) * 16 > table) return {};
  if (body < 16 || body > 0x80000 || table + size_t(sounds + 1) * 2 > size || u16(d, table) != 0 || u16(d, table + size_t(sounds) * 2) * 8u != body) return {};
  std::vector<uint8_t> out(kTones + size_t(programs) * 512 + 512);
  std::memcpy(out.data(), "pBAV", 4);
  out[4] = 7;
  std::memcpy(&out[16], &d[16], 16);
  size_t from = 32 + size_t(programs) * 16;
  for (int p = 0; p < programs; ++p) {
    std::memcpy(&out[kPrograms + size_t(p) * 16], &d[32 + size_t(p) * 16], 16);
    const int here = d[32 + size_t(p) * 16];
    if (here > 16) return {};
    for (int t = 0; t < here; ++t) {
      const size_t at = from + size_t(p) * most * 32 + size_t(t) * 32;
      if (at + 32 > table) return {};
      std::memcpy(&out[kTones + size_t(p) * 512 + size_t(t) * 32], &d[at], 32);
    }
  }
  for (int i = 1; i <= sounds; ++i) {
    const int size8 = u16(d, table + size_t(i) * 2) - u16(d, table + size_t(i - 1) * 2);
    if (size8 < 0) return {};
    out[out.size() - 512 + size_t(i) * 2] = uint8_t(size8), out[out.size() - 512 + size_t(i) * 2 + 1] = uint8_t(size8 >> 8);
  }
  return out;
}

std::vector<uint8_t> gianHead(const std::vector<uint8_t>& d, uint32_t address, uint32_t body) {
  if (d.size() < 0x150 || std::memcmp(d.data(), "Gian", 4) != 0 || (body & 15)) return {};
  // (Dino Crisis 2 leaves out what Sony's library doesn't use: 4 bytes for a program, 16 for a tone.)
  const bool brief = d[4] == 3;
  const size_t kProgram = brief ? 4 : 8, kTone = brief ? 16 : 24, kFirst = 16 + 16 * kProgram, kBlock = 16 * kTone;
  const int programs = u16(d, 6);
  if (programs < 1 || programs > 16 || d.size() < kFirst + size_t(programs) * kBlock) return {};
  // The sounds, in the order they lie in: a number for each.
  std::map<uint32_t, int> sounds;
  const auto place = [&](size_t t) { return uint32_t(u16(d, t + kTone - 2)) * 8 - address; };
  for (int p = 0; p < programs; ++p) for (int i = 0; i < std::min<int>(d[16 + size_t(p) * kProgram], 16); ++i) {
    const uint32_t at = place(kFirst + size_t(p) * kBlock + size_t(i) * kTone);
    if (at < body) sounds[at] = 0;
  }
  if (sounds.empty() || sounds.size() > 250) return {};
  std::vector<uint8_t> out(kTones + size_t(programs) * 512 + 512);
  std::memcpy(out.data(), "pBAV", 4);
  out[4] = 7, out[18] = uint8_t(programs), out[24] = d[12] & 127, out[25] = d[13] & 127;
  // (A stretch before the first sound counts as a sound of its own.)
  int count = 0, tones = 0;
  uint32_t last = 0;
  const auto until = [&](uint32_t at) {
    const uint32_t size8 = (at - last) / 8;
    ++count, out[out.size() - 512 + size_t(count) * 2] = uint8_t(size8), out[out.size() - 512 + size_t(count) * 2 + 1] = uint8_t(size8 >> 8), last = at;
  };
  for (auto& [at, number] : sounds) {
    if (at > last || (count == 0 && at > 0)) until(at);
    number = count + 1;
  }
  until(body);
  for (int p = 0; p < programs; ++p) {
    const uint8_t* program = &d[16 + size_t(p) * kProgram];
    const int here = std::min<int>(program[0], 16);
    int kept = 0;
    out[kPrograms + size_t(p) * 16 + 1] = program[1], out[kPrograms + size_t(p) * 16 + 4] = program[brief ? 2 : 4];
    for (int i = 0; i < here; ++i) {
      const size_t t = kFirst + size_t(p) * kBlock + size_t(i) * kTone;
      const auto sound = sounds.find(place(t));
      if (sound == sounds.end()) continue;
      uint8_t* to = &out[kTones + size_t(p) * 512 + size_t(kept++) * 32];
      if (brief) to[1] = d[t], std::memcpy(to + 2, &d[t + 1], 6), to[12] = d[t + 7], to[13] = d[t + 8], std::memcpy(to + 16, &d[t + 10], 4);
      else std::memcpy(to, &d[t], 20);
      to[20] = uint8_t(p), to[22] = uint8_t(sound->second);
    }
    // (A program without a tone would push the others' tones out of their places.)
    if (!kept) kept = 1, out[kTones + size_t(p) * 512 + 6] = 127, out[kTones + size_t(p) * 512 + 7] = 1;
    out[kPrograms + size_t(p) * 16] = uint8_t(kept), tones += kept;
  }
  out[20] = uint8_t(tones), out[21] = uint8_t(tones >> 8), out[22] = uint8_t(count);
  return out;
}

std::vector<uint8_t> gianSong(const std::vector<uint8_t>& d) {
  if (d.size() < 24 || u16(d, 0) != 0x100) return {};
  const uint32_t beat = u16(d, 2), micro = u32(d, 4);
  if (beat < 24 || beat > 960 || micro < 60000 || micro > 6000000) return {};
  std::vector<uint8_t> out{'p', 'Q', 'E', 'S', 0, 0, 0, 1, uint8_t(beat >> 8), uint8_t(beat), uint8_t(micro >> 16), uint8_t(micro >> 8), uint8_t(micro), 4, 2};
  uint32_t wait = 0;
  for (size_t p = 8; p + 1 < d.size();) {
    const int first = d[p++], status = first | 128;
    if ((status & 0xF0) == 0xA0) { wait += d[p++]; continue; }  // (only a wait)
    if (wait > 2000000) return {};
    for (int shift = 14; shift > 0; shift -= 7) if (wait >> shift) out.push_back(uint8_t(128 | (wait >> shift & 127)));
    out.push_back(uint8_t(wait & 127)), out.push_back(uint8_t(status));
    wait = 0;
    const int kind = status == 0xFF ? d[p] : 0;
    const int size = status == 0xFF ? (kind == 0x51 ? 4 : kind == 0x2F ? 2 : 0) : (status & 0xE0) == 0xC0 ? 1 : 2;
    if (!size || p + size_t(size) > d.size()) return {};
    out.insert(out.end(), d.begin() + int64_t(p), d.begin() + int64_t(p) + size), p += size_t(size);
    if (kind == 0x2F) return out;
    if (first & 128 && p < d.size()) wait = d[p++];
  }
  return {};
}

std::vector<uint8_t> squeezedSong(const std::vector<uint8_t>& d) {
  if (d.size() < 24) return {};
  const uint32_t size = u32(d, 0), micro = u32(d, 4), beat = u16(d, 8);
  if (size < 24 || size > d.size() || micro < 60000 || micro > 6000000 || beat < 24 || beat > 960) return {};
  std::vector<uint8_t> out{'p', 'Q', 'E', 'S', 0, 0, 0, 1, uint8_t(beat >> 8), uint8_t(beat), uint8_t(micro >> 16), uint8_t(micro >> 8), uint8_t(micro), d[10], d[11], 0};
  out.insert(out.end(), d.begin() + 12, d.begin() + size);
  return out;
}

namespace {

bool sonyVab(Ps2Score& score, const std::vector<uint8_t>& d, std::vector<uint8_t> body) {
  VabHead head;
  if (!vabHead(d, head) || head.starts.empty()) return false;
  score.instruments.assign(128, {});
  const double master = d[24] ? d[24] / 127.0 : 1;
  int block = 0;
  for (int program = 0; program < 128; ++program) {
    const size_t p = kPrograms + size_t(program) * 16;
    const int tones = d[p];
    if (!tones) continue;
    // (The tones' blocks are there only for the programs that have any, in their order.)
    if (block >= head.programs) break;
    const size_t first = kTones + size_t(block++) * 512;
    for (int i = 0; i < std::min(tones, 16); ++i) {
      const size_t t = first + size_t(i) * 32;
      const int sound = int16_t(u16(d, t + 22));
      if (sound < 1 || sound > int(head.starts.size())) continue;
      Tone tone;
      tone.sound = head.starts[size_t(sound) - 1];
      tone.root = d[t + 4] - std::min<int>(d[t + 5], 127) / 128.0 - 12 * std::log2(44100.0 / kRate);
      tone.keyLow = d[t + 6], tone.keyHigh = d[t + 7] ? d[t + 7] : 127;
      tone.volume = float(d[t + 2] / 127.0 * d[p + 1] / 127.0 * master);
      tone.pan = d[t + 3] & 127, tone.panAlso = d[p + 4] & 127;
      tone.echo = d[t + 1] & 4 ? 2 : 0;
      tone.bendDown = d[t + 12] & 127, tone.bendUp = d[t + 13] & 127;
      tone.adsr1 = u16(d, t + 16), tone.adsr2 = u16(d, t + 18);
      if (tone.sound < body.size() && tone.keyLow <= tone.keyHigh) score.instruments[size_t(program)].push_back(tone);
    }
  }
  score.body = std::move(body);
  score.law = 's', score.chip = 44100;
  score.echoKind = 5, score.echoDepth = 40;
  return true;
}

// The songs of a file: where the notes of each begin and end, its beat and its speed.
struct SeqPart { size_t from = 0, to = 0; int division = 480; uint32_t micro = 500000;
  bool plain = false;               // "SSsq"
  bool midi = false, brief = false;  // a MIDI file, with one track; brief: a key that is let go says no strength
};
bool seqNotes(const std::vector<uint8_t>& d, const SeqPart& part, Ps2Score* s, size_t* end);
std::vector<SeqPart> seqParts(const std::vector<uint8_t>& d) {
  std::vector<SeqPart> parts;
  // "SSsq" (The Legend of Dragoon): twelve bytes with the beat and the speed, the word, sixteen channels, then the notes.
  // (The first has no wait before it: the byte there is the channels' last, a 0.)
  if (d.size() > 0x120 && std::memcmp(d.data() + 12, "SSsq", 4) == 0) {
    const int beats = u16(d, 4);
    if (u16(d, 2) >= 24 && u16(d, 2) <= 1920 && beats >= 20 && beats <= 600 && d[0x10F] == 0) parts.push_back({0x10F, d.size(), int(u16(d, 2)), uint32_t(60000000 / beats), true});
    return parts;
  }
  // A MIDI file (Brave Fencer Musashi; its loops are Sony's).
  if (d.size() > 40 && std::memcmp(d.data(), "MThd", 4) == 0) {
    if (big(d, 4, 4) != 6 || big(d, 8, 2) != 0 || big(d, 10, 2) != 1 || std::memcmp(d.data() + 14, "MTrk", 4) != 0) return parts;
    SeqPart part{22, d.size(), int(big(d, 12, 2)), 500000};
    part.midi = true;
    if (part.division < 24 || part.division > 1920) return parts;
    for (const bool brief : {false, true}) {
      part.brief = brief;
      if (!parts.empty() || !seqNotes(d, part, nullptr, nullptr)) continue;
      parts.push_back(part);
    }
    return parts;
  }
  if (d.size() < 17 || std::memcmp(d.data(), "pQES", 4) != 0) return parts;
  if (big(d, 4, 4) == 1) {
    parts.push_back({15, d.size(), int(big(d, 8, 2)), big(d, 10, 3)});
  } else if (big(d, 4, 2) == 0) {
    // SEP: after the version, one song after another: number, beat, speed, rhythm, length, notes.
    for (size_t at = 6; at + 13 < d.size() && parts.size() < 256;) {
      const size_t size = big(d, at + 9, 4);
      if (size < 4 || size > (1u << 20) || at + 13 + size > d.size()) break;
      if (big(d, at, 2) != parts.size()) break;
      parts.push_back({at + 13, at + 13 + size, int(big(d, at + 2, 2)), big(d, at + 4, 3)});
      at += 13 + size;
    }
  }
  std::erase_if(parts, [](const SeqPart& p) { return p.division < 24 || p.division > 1920 || p.micro < 60000 || p.micro > 6000000; });
  return parts;
}

// Follows the notes; false when they are none. `end`: behind the last of them.
bool seqNotes(const std::vector<uint8_t>& d, const SeqPart& part, Ps2Score* s, size_t* end) {
  size_t p = part.from;
  uint32_t tick = 0, lastNote = 0;
  int status = 0, notes = 0;
  bool over = false;
  struct Loop { size_t at; uint32_t tick; int left; };
  std::vector<Loop> loops;
  bool counting = false;  // the next "6" says how often
  int asked = -1, what = -1, again = 0;
  const auto put = [&](Event::Kind kind, int channel, double value, int a = 0, int b = 0) {
    if (!s) return;
    Event e;
    e.tick = tick, e.kind = kind, e.channel = uint8_t(channel), e.a = uint8_t(a), e.b = uint8_t(b), e.value = value;
    s->events.push_back(e);
  };
  // Sony's library goes by whole beats a minute, and by tenths of a tick for each picture.
  const auto speed = [&](uint32_t micro) {
    if (part.plain || part.midi) return 60000000.0 / micro;  // (not through Sony's library)
    const double beats = std::max(1.0, std::floor(60000000.0 / micro + 0.5)), steps = std::floor(part.division * beats * 10 / 3600 + 0.5);
    return steps >= 1 ? steps * 3600 / (part.division * 10) : beats;
  };
  put(Event::Tempo, 0, speed(part.micro));
  if (part.plain) {
    for (int c = 0; c < 16; ++c) {
      const uint8_t* b = &d[0x10 + size_t(c) * 16];
      if (b[2] < 128) put(Event::Program, c, b[2]);
      put(Event::Volume, c, b[3] & 127), put(Event::Pan, c, b[4] & 127), put(Event::Bend, c, (b[10] - 64) / 64.0);
      put(Event::SwayDepth, c, b[9] & 127), put(Event::Sway, c, b[12] & 127);
    }
  }
  int64_t loopFrom = -1, loopTo = -1;
  for (size_t most = 600000; most > 0 && !over; --most) {
    uint32_t wait = 0;
    for (int i = 0; i < 4 && p < part.to; ++i) {
      const int b = d[p++];
      wait = wait << 7 | uint32_t(b & 127);
      if (!(b & 128)) break;
    }
    if (p >= part.to) break;
    tick += wait;
    int b = d[p++];
    if (b < 128) {
      if (!status) return false;
      b = status, --p;
    } else if (b != 0xFF) {
      status = b;
    }
    const int channel = b & 15;
    const auto next = [&]() -> int { return p < part.to ? d[p++] : 0; };
    switch (b & 0xF0) {
      case 0x80: {
        const int key = next(), strength = part.brief ? 0 : next();
        if (part.midi && (key | strength) & 128) return false;
        put(Event::Off, channel, 0, key & 127);
        break;
      }
      case 0x90: {
        const int key = next(), strength = next();
        if ((key | strength) & 128) return false;
        put(strength ? Event::Note : Event::Off, channel, 0, key, strength);
        if (strength) ++notes;
        lastNote = tick;
        break;
      }
      case 0xB0: {
        const int control = next(), value = next();
        if ((control | value) & 128) return false;
        if (control == 99) asked = value;
        if (part.plain) {
          // (The Legend of Dragoon: a part again as often as 98 or 6 said, 127 for ever; its own vibrato.)
          if (control == 1) put(Event::SwayDepth, channel, value);
          else if (control == 2) put(Event::Sway, channel, value);
          else if (control == 6 || control == 98) again = value;
          else if (control == 99 && value == 20) loops.assign(1, {p, tick, 0});
          else if (control == 99 && value == 30 && !loops.empty()) {
            Loop& loop = loops.back();
            if (again == 127) {
              if (tick > loop.tick) loopFrom = loop.tick, loopTo = tick, over = true;
              loops.clear();
            } else if (loop.left < again && tick > loop.tick) {
              ++loop.left, p = loop.at;
            } else {
              loops.clear();
            }
          }
          if (control != 7 && control != 10 && control != 64) break;
        }
        if (control == 7) put(Event::Volume, channel, value);
        else if (control == 10) put(Event::Pan, channel, value);
        else if (control == 11) put(Event::Expression, channel, value);
        else if (control == 64) put(Event::Pedal, channel, value >= 64);
        else if (control == 99 && value == 20) {
          if (loops.size() < 8) loops.push_back({p, tick, 0}), counting = true;
        } else if (control == 6 && counting) {
          loops.back().left = value, counting = false;
        } else if (control == 98) {
          what = value;
        } else if (control == 6 && asked == 16 && s && lastNote == 0) {
          // (For every tone: which echo, and how much of it.)
          if (what == 15 && value < 10) s->echoKind = value;
          if (what == 16) s->echoDepth = value;
        } else if (control == 99 && value == 30 && !loops.empty()) {
          Loop& loop = loops.back();
          counting = false;
          if (loop.left == 0 || loop.left >= 127) {
            // For ever (what stands behind it is never played).
            if (tick > loop.tick) loopFrom = loop.tick, loopTo = tick, over = true;
            loops.pop_back();
          } else if (--loop.left > 0) {
            const Loop again = loop;
            p = again.at;
            loops.back().tick = tick;
          } else {
            loops.pop_back();
          }
        }
        break;
      }
      case 0xC0: put(Event::Program, channel, next() & 127); break;
      case 0xE0: {
        if (part.plain) { put(Event::Bend, channel, (next() - 64) / 64.0); break; }
        const int low = next(), high = next(); put(Event::Bend, channel, ((low & 127) + (high & 127) * 128 - 8192) / 8192.0); break; }
      case 0xF0: {
        const int kind = b == 0xFF ? next() : -1;
        if (kind == 0x2F) { over = true; break; }
        if (part.midi) {
          const int size = next();
          if (kind < 0 || kind > 127 || size > 127 || p + size_t(size) > part.to) return false;
          if (kind == 0x51 && size == 3) if (const uint32_t m = big(d, p, 3); m) put(Event::Tempo, 0, speed(m));
          p += size_t(size);
          break;
        }
        if (kind != 0x51) return false;
        if (part.plain) {
          const int beats = next();
          const int all = beats | next() << 8;
          if (all) put(Event::Tempo, 0, all);
          break;
        }
        const uint32_t micro = uint32_t(next()) << 16;
        const uint32_t middle = uint32_t(next()) << 8, low = uint32_t(next());
        if (micro | middle | low) put(Event::Tempo, 0, speed(micro | middle | low));
        break;
      }
      default: return false;
    }
  }
  if (end) *end = p;
  if (notes < 2 || (part.midi && !over)) return false;
  if (s) {
    s->end = tick;
    s->loopStart = loopFrom, s->loopEnd = loopTo;
    // No loop written: the game starts the whole song again. (Not a fanfare: those are short, or end in silence.)
    if (loopTo < 0 && over && tick > lastNote / 2 && tick - std::min(tick, lastNote) < uint32_t(part.division) * 2) {
      double seconds = 0;
      double micro = part.micro;
      uint32_t before = 0;
      for (const Event& e : s->events) {
        seconds += (e.tick - before) * micro / part.division / 1e6, before = e.tick;
        if (e.kind == Event::Tempo) micro = 60000000.0 / e.value;
      }
      if (seconds >= 25) s->loopStart = 0, s->loopEnd = std::max<int64_t>(tick, 1);
    }
  }
  return true;
}

} // namespace

// Konami's "KDT1" (Silent Hill, Suikoden II, Vandal Hearts II), with Sony's banks: a track for each instrument, one after
// another; the beat and how long each track is stand in front. A command is a controller's number and 128; a value of 128
// and more says that the next command has no wait before it. 0xCA and 0xCB (nothing to wait for) let the last key go. 0xC6
// says which channel the track plays on. (The tempo and the controllers were read from the driver in Suikoden II.)
namespace {
bool kdtNotes(const std::vector<uint8_t>& d, Ps2Score* s) {
  if (d.size() < 32 || std::memcmp(d.data(), "KDT1", 4) != 0) return false;
  const uint32_t size = u32(d, 4), division = u32(d, 8);
  const int count = u16(d, 12);
  if (size > d.size() || division < 24 || division > 1920 || count < 1 || count > 40) return false;
  std::vector<std::pair<size_t, size_t>> tracks;
  size_t at = 16 + size_t(count) * 2;
  for (int i = 0; i < count; ++i) {
    const size_t long_ = u16(d, 16 + size_t(i) * 2);
    if (long_ < 2 || at + long_ > size) return false;
    tracks.push_back({at, at + long_}), at += long_;
  }
  // The driver steps 577.7 times a second (its timer: 4233600 / 7328), by twice the tempo's number and 2 more out of 256,
  // in ticks of a 96th or a 120th of a beat, whatever the song's own.
  const int beat = division == 192 || division == 288 || division == 384 || division == 768 ? 96 : division == 48 || division == 96 || division == 240 || division == 360 || division == 480 || division == 960 ? 120 : int(division);
  const auto beats = [&](int value) { return (value * 2 + 2) * (4233600.0 / 7328) / 256 * 60 / beat; };
  struct Round { int64_t from = -1, to = -1; };
  std::vector<Round> rounds(tracks.size());
  int notes = 0, tempo = 0, kind = -1, much = -1;
  uint32_t end = 0;
  // First every track is read to its end; then, with its loop as often as the longest one asks for, for its notes.
  int64_t from = -1, long_ = 0;
  for (int pass = 0; pass < (s ? 2 : 1); ++pass) {
    for (size_t n = 0; n < tracks.size(); ++n) {
      size_t p = tracks[n].first;
      const size_t to = tracks[n].second;
      uint32_t tick = 0;
      size_t back = 0;
      int key = 0, asked = -1, what = -1, channel = 0, bank = 0;
      bool now = false, over = false;
      const auto put = [&](Event::Kind event, double value, int a = 0, int b = 0) {
        if (!pass) return;
        Event e;
        e.tick = tick, e.kind = event, e.channel = uint8_t(channel), e.a = uint8_t(a), e.b = uint8_t(b), e.value = value;
        s->events.push_back(e);
      };
      for (size_t most = 400000; most > 0 && !over; --most) {
        if (!now) {
          uint32_t wait = 0;
          for (int i = 0; i < 4 && p < to; ++i) {
            const int b = d[p++];
            wait = wait << 7 | uint32_t(b & 127);
            if (!(b & 128)) break;
          }
          tick += wait;
        }
        if (p >= to) return false;
        if (pass && from >= 0 && rounds[n].from >= 0 && int64_t(tick) >= from + long_) break;
        const int command = d[p++];
        now = false;
        if (command == 0xCA || command == 0xCB) { put(Event::Off, 0, key), now = command == 0xCB; continue; }
        if (p >= to) return false;
        const int value = d[p] & 127;
        now = d[p++] & 128;
        if (command < 128) {
          key = command;
          put(value ? Event::Note : Event::Off, 0, command, value);
          if (!pass) notes += value > 0;
          continue;
        }
        switch (command) {
          case 0xFF: over = true; break;
          case 0xC6: channel = value & 15; break;
          case 0xC7: put(Event::Tempo, beats(value)), tempo = 1; break;
          case 0xC8: put(Event::Bend, (value - 64) / 64.0); break;
          case 0x80: bank = value; break;
          case 0xC9: put(Event::Program, s && s->instruments.size() > 128 ? bank * 128 + value : value); break;
          case 0x87: put(Event::Volume, value); break;
          case 0x8A: put(Event::Pan, value); break;
          case 0x8B: put(Event::Expression, value); break;
          case 0xDB: put(Event::Echo, value > 0); break;
          case 0xE2: what = value; break;
          case 0xE3:
            asked = value;
            if (value == 20) back = p, rounds[n].from = pass ? rounds[n].from : int64_t(tick);
            if (value == 30 && back) {
              if (!pass) rounds[n].to = tick, over = true;
              else p = back, now = false;
            }
            break;
          case 0x86:
            if (asked == 16 && what == 15 && kind < 0) kind = value;
            if (asked == 16 && what == 16 && much < 0) much = value;
            break;
          default: break;
        }
      }
      if (!pass) {
        if (rounds[n].to <= rounds[n].from) rounds[n] = {};
        end = std::max(end, tick);
        if (rounds[n].from >= 0) from = std::max(from, rounds[n].from), long_ = std::max(long_, rounds[n].to - rounds[n].from);
      }
    }
    if (!pass && notes < 2) return false;
  }
  if (s) {
    if (!tempo) s->events.insert(s->events.begin(), Event{0, Event::Tempo, 0, 0, 0, beats(51), 0});
    s->division = int(division);
    s->end = from >= 0 ? from + long_ : end, s->loopStart = from, s->loopEnd = from >= 0 ? from + long_ : -1;
    if (kind >= 0 && kind < 10) s->echoKind = kind;
    if (much >= 0) s->echoDepth = much;
  }
  return true;
}
bool kdt(const std::vector<uint8_t>& d) { return d.size() > 16 && std::memcmp(d.data(), "KDT1", 4) == 0; }
} // namespace

int seqSongs(const std::vector<uint8_t>& song) { return kdt(song) ? kdtNotes(song, nullptr) : int(seqParts(song).size()); }

int64_t seqSize(const std::vector<uint8_t>& song) {
  if (kdt(song)) return kdtNotes(song, nullptr) ? int64_t(u32(song, 4)) : 0;
  const auto parts = seqParts(song);
  if (parts.empty()) return 0;
  if (!parts[0].plain && !parts[0].midi && big(song, 4, 4) != 1) return int64_t(parts.back().to);
  size_t end = 0;
  return seqNotes(song, parts[0], nullptr, &end) ? int64_t(end) : 0;
}

// The banks of "SSsq" songs: "SShd" behind twelve bytes (the head's size, the sounds'), a table of where its parts lie, and
// the first part: how many programs, where each is; a program: how many tones, loudness, place, bend; a tone: 16 bytes.
bool sshdHead(const std::vector<uint8_t>& d, VabHead& head) {
  if (d.size() < 32 || std::memcmp(d.data() + 12, "SShd", 4) != 0) return false;
  head.size = u32(d, 0), head.body = u32(d, 4), head.programs = 0, head.starts.clear();
  if (head.size < 0x90 || head.size > 0x20000 || head.body < 0x40 || head.body > 0x80000 || (head.body & 15)) return false;
  const uint32_t at = u32(d, 16);
  if (at < 0x20 || at + 4 > head.size) return false;  // (no programs: sound effects)
  if (d.size() < size_t(head.size)) return true;
  std::set<uint32_t> starts;
  for (int i = 0; i <= u16(d, at) && i < 128; ++i) {
    const uint32_t offset = u16(d, at + 2 + size_t(i) * 2);
    if (offset == 0xFFFF || at + offset + 24 > head.size) continue;
    ++head.programs;
    for (int k = 0; k <= d[at + offset] && at + offset + 24 + size_t(k) * 16 <= size_t(head.size); ++k) starts.insert(uint32_t(u16(d, at + offset + 12 + size_t(k) * 16)) * 8);
  }
  for (const uint32_t s : starts) if (s < head.body) head.starts.push_back(s);
  head.sounds = int(head.starts.size());
  return head.programs > 0 && !head.starts.empty();
}

namespace {
bool sonyShd(Ps2Score& score, const std::vector<uint8_t>& d, std::vector<uint8_t> body) {
  VabHead head;
  if (!sshdHead(d, head) || head.starts.empty()) return false;
  const uint32_t at = u32(d, 16);
  score.instruments.assign(128, {});
  for (int i = 0; i <= u16(d, at) && i < 128; ++i) {
    const uint32_t offset = u16(d, at + 2 + size_t(i) * 2);
    if (offset == 0xFFFF || at + offset + 24 > d.size()) continue;
    const uint8_t* p = &d[at + offset];
    // 255: a sound for every key from one on (their number stands apart); 128 more: all the tones that have the key; else the first of them.
    const bool each = p[0] == 0xFF, all = p[0] & 128;
    std::array<bool, 128> taken{};
    for (int k = 0; k <= (each ? std::min<int>(p[7], 127) : p[0] & 127) && at + offset + 24 + size_t(k) * 16 <= d.size(); ++k) {
      const uint8_t* t = p + 8 + k * 16;
      Tone tone;
      tone.keyLow = t[0] & 127, tone.keyHigh = t[1] & 127;
      tone.sound = uint32_t(t[4] | t[5] << 8) * 8;
      tone.root = (t[2] & 127) - int8_t(t[3]) / 16.0 - 12 * std::log2(44100.0 / kRate);
      tone.adsr1 = uint16_t(t[6] | t[7] << 8), tone.adsr2 = uint16_t(t[8] | t[9] << 8);
      tone.volume = float(p[1] / 128.0 * t[11] / 128.0);
      tone.pan = t[12] & 127, tone.panAlso = p[2] & 127;
      tone.bendUp = tone.bendDown = t[15] & 16 ? p[4] & 127 : t[13] & 127;
      tone.sways = t[15] & 32;
      tone.echo = t[15] & 128 ? 2 : 0;
      if (each) tone.keyLow = tone.keyHigh = std::min(127, p[6] + k);
      if (tone.sound >= body.size() || tone.keyLow > tone.keyHigh) continue;
      if (all || each) { score.instruments[size_t(i)].push_back(tone); continue; }
      for (int key = tone.keyLow, high = tone.keyHigh; key <= high; ++key) {
        if (taken[size_t(key)]) continue;
        tone.keyLow = key;
        while (key <= high && !taken[size_t(key)]) taken[size_t(key++)] = true;
        tone.keyHigh = key - 1;
        score.instruments[size_t(i)].push_back(tone);
      }
    }
  }
  if (const uint32_t ramp = u32(d, 20); ramp >= 0x20 && size_t(ramp) + 130 <= d.size()) score.ramp.assign(d.begin() + ramp + 2, d.begin() + ramp + 130);
  score.body = std::move(body);
  score.law = 'd', score.chip = 44100, score.echoKind = 3, score.echoDepth = 48;
  score.echoKind = 5, score.echoDepth = 40;
  return true;
}
} // namespace

bool hmpkHead(const std::vector<uint8_t>& d, uint32_t& headSize, uint32_t& song, uint32_t& body) {
  if (d.size() < 48 || std::memcmp(d.data(), "hMPK", 4) != 0) return false;
  headSize = u16(d, 12), song = u16(d, 14), body = u32(d, 16);
  int tones = 0;
  if (d[7] < 1 || d[7] > 64 || headSize < 0x30 || d.size() < 20u + d[7] * 4u) return false;
  for (int p = 0; p < d[7]; ++p) tones += d[20 + size_t(p) * 4];
  return tones > 0 && 20u + d[7] * 4u + uint32_t(tones) * 20 <= headSize && song > 40 && body > 0x40 && body <= 0x80000;
}

std::shared_ptr<Ps2Score> hmpkScore(const std::vector<uint8_t>& d, const std::vector<uint8_t>& head, std::vector<uint8_t> body) {
  uint32_t headSize = 0, songSize = 0, bodySize = 0;
  if (!hmpkHead(head, headSize, songSize, bodySize) || head.size() < headSize || d.size() < 40 || std::memcmp(d.data(), "MThd", 4) != 0) return nullptr;
  auto score = std::make_shared<Ps2Score>();
  score->instruments.assign(128, {});
  size_t t = 20 + size_t(head[7]) * 4;
  for (int p = 0; p < head[7]; ++p) {
    const uint8_t* program = &head[20 + size_t(p) * 4];
    for (int i = 0; i < program[0]; ++i, t += 20) {
      const uint8_t* b = &head[t];
      Tone tone;
      tone.sound = uint32_t(b[16] | b[17] << 8 | b[18] << 16);
      tone.adsr1 = uint16_t(b[12] | b[13] << 8), tone.adsr2 = uint16_t(b[14] | b[15] << 8);
      tone.volume = float(b[3] / 127.0 * program[2] / 127.0);
      tone.pan = b[1] & 127, tone.panAlso = program[3] & 127;
      tone.root = b[4] - std::min<int>(b[5], 127) / 128.0 - 12 * std::log2(44100.0 / kRate);
      tone.keyLow = b[8] & 127, tone.keyHigh = b[9] & 127;
      tone.bendDown = b[10] ? b[10] & 127 : 2, tone.bendUp = b[11] ? b[11] & 127 : 2;
      if (tone.sound < body.size() && tone.keyLow <= tone.keyHigh) score->instruments[size_t(p)].push_back(tone);
    }
  }
  score->body = std::move(body);
  score->law = 's', score->chip = 44100, score->echoKind = 5, score->echoDepth = 40;
  score->division = int(big(d, 12, 2));
  if (score->division < 24 || score->division > 1920) return nullptr;

  std::vector<std::pair<size_t, size_t>> tracks;
  for (size_t at = 14; at + 8 <= d.size() && tracks.size() < std::min<size_t>(64, big(d, 10, 2)) && std::memcmp(&d[at], "MTrk", 4) == 0;) {
    const size_t size = big(d, at + 4, 4);
    if (at + 8 + size > d.size()) return nullptr;
    tracks.push_back({at + 8, at + 8 + size}), at += 8 + size;
  }
  if (tracks.empty()) return nullptr;
  // Every track goes round by itself, all of them as long: first where, then the notes, as often as the longest asks for.
  struct Round { int64_t from = -1, to = -1; };
  std::vector<Round> rounds(tracks.size());
  int64_t from = -1, long_ = 0;
  uint32_t end = 0;
  int notes = 0, kind = -1, much = -1;
  for (int pass = 0; pass < 2; ++pass) {
    for (size_t n = 0; n < tracks.size(); ++n) {
      size_t p = tracks[n].first, back = 0;
      const size_t to = tracks[n].second;
      uint32_t tick = 0;
      int status = 0, asked = -1, what = -1;
      bool over = false;
      const auto put = [&](Event::Kind event, int channel, double value, int a = 0, int b = 0) {
        if (!pass) return;
        Event e;
        e.tick = tick, e.kind = event, e.channel = uint8_t(channel), e.a = uint8_t(a), e.b = uint8_t(b), e.value = value;
        score->events.push_back(e);
      };
      for (size_t most = 400000; most > 0 && !over && p < to; --most) {
        uint32_t wait = 0;
        for (int i = 0; i < 4 && p < to; ++i) {
          const int b = d[p++];
          wait = wait << 7 | uint32_t(b & 127);
          if (!(b & 128)) break;
        }
        tick += wait;
        if (p >= to) break;
        if (pass && from >= 0 && rounds[n].from >= 0 && int64_t(tick) >= from + long_) break;
        if (d[p] & 128) status = d[p++];
        const int channel = status & 15;
        const auto next = [&]() -> int { return p < to ? d[p++] : 0; };
        switch (status & 0xF0) {
          case 0x80: put(Event::Off, channel, 0, next() & 127); break;  // (says no strength)
          case 0x90: {
            const int key = next(), strength = next();
            if ((key | strength) & 128) return nullptr;
            put(strength ? Event::Note : Event::Off, channel, 0, key, strength);
            if (!pass) notes += strength > 0;
            break;
          }
          case 0xB0: {
            const int control = next(), value = next();
            if ((control | value) & 128) return nullptr;
            if (control == 7) put(Event::Volume, channel, value);
            else if (control == 10) put(Event::Pan, channel, value);
            else if (control == 11) put(Event::Expression, channel, value);
            else if (control == 64) put(Event::Pedal, channel, value >= 64);
            else if (control == 98) what = value;
            else if (control == 6 && asked == 16 && what == 15 && kind < 0) kind = value;
            else if (control == 6 && asked == 16 && what == 16 && much < 0) much = value;
            else if (control == 99) {
              asked = value;
              if (value == 20) back = p, rounds[n].from = pass ? rounds[n].from : int64_t(tick);
              if (value == 30 && back) {
                if (!pass) rounds[n].to = tick, over = true;
                else p = back;
              }
            }
            break;
          }
          case 0xC0: put(Event::Program, channel, next() & 127); break;
          case 0xD0: next(); break;
          case 0xE0: { const int low = next(), high = next(); put(Event::Bend, channel, ((low & 127) + (high & 127) * 128 - 8192) / 8192.0); break; }
          case 0xF0: {
            if (status == 0xF5) { next(), next(); break; }  // (where the game may go on instead)
            if (status != 0xFF) return nullptr;
            const int which = next(), size = next();
            if (which == 0x2F) { over = true; break; }
            if (which == 0x51 && size == 3 && p + 3 <= to) if (const uint32_t m = big(d, p, 3); m) put(Event::Tempo, 0, 60000000.0 / m);
            p += size_t(size);
            break;
          }
          default: return nullptr;
        }
      }
      if (!pass) {
        if (rounds[n].to <= rounds[n].from) rounds[n] = {};
        end = std::max(end, tick);
        if (rounds[n].from >= 0) from = std::max(from, rounds[n].from), long_ = std::max(long_, rounds[n].to - rounds[n].from);
      }
    }
    if (!pass && notes < 2) return nullptr;
  }
  score->end = from >= 0 ? from + long_ : end, score->loopStart = from, score->loopEnd = from >= 0 ? from + long_ : -1;
  if (kind >= 0 && kind < 10) score->echoKind = kind;
  if (much >= 0) score->echoDepth = much;
  score->finish();
  return score;
}

std::shared_ptr<Ps2Score> layeredScore(const std::vector<uint8_t>& song, std::vector<VabPart> parts) {
  auto score = std::make_shared<Ps2Score>();
  std::vector<std::vector<Tone>> all(256);
  std::vector<uint8_t> sounds;
  for (VabPart& part : parts) {
    Ps2Score one;
    if (part.slot < 0 || part.slot > 1 || !sonyVab(one, part.head, std::move(part.body))) return nullptr;
    for (size_t p = 0; p < one.instruments.size(); ++p) {
      if (one.instruments[p].empty()) continue;
      for (Tone& t : one.instruments[p]) t.sound += uint32_t(sounds.size());
      all[size_t(part.slot) * 128 + p] = std::move(one.instruments[p]);
    }
    sounds.insert(sounds.end(), one.body.begin(), one.body.end());
  }
  if (sounds.empty()) return nullptr;
  score->instruments = std::move(all), score->body = std::move(sounds);
  score->law = 's', score->chip = 44100, score->echoKind = 5, score->echoDepth = 40;
  if (!kdtNotes(song, score.get())) return nullptr;
  score->finish();
  return score;
}

std::shared_ptr<Ps2Score> seqScore(const std::vector<uint8_t>& song, int index, const std::vector<uint8_t>& head, std::vector<uint8_t> body) {
  if (kdt(song)) {
    auto score = std::make_shared<Ps2Score>();
    if (index || !sonyVab(*score, head, std::move(body)) || !kdtNotes(song, score.get())) return nullptr;
    score->finish();
    return score;
  }
  const auto parts = seqParts(song);
  if (index < 0 || size_t(index) >= parts.size()) return nullptr;
  auto score = std::make_shared<Ps2Score>();
  if (!(parts[size_t(index)].plain ? sonyShd(*score, head, std::move(body)) : sonyVab(*score, head, std::move(body)))) return nullptr;
  score->division = parts[size_t(index)].division;
  if (!seqNotes(song, parts[size_t(index)], score.get(), nullptr)) return nullptr;
  score->finish();
  return score;
}
