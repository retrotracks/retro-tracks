// Songs written for the AdLib card with AdLib's own programs, Visual Composer (.ROL) and the Musical Instrument Digital
// Interface kit (.MUS beside a .SND of instruments), and with the HSC tracker. All three set the chip's registers
// directly, so the song is worked out once as the list of register writes that the card would have got.
// Also MicroProse's collections: GM.CAT (X-COM, Transport Tycoon), all songs of a game in one file with their names, and
// ADLIB.CAT / BMUSIC.CAT (Harrier Jump Jet, Formula 1 Grand Prix, The Legacy), each song with its own AdLib instruments.
#include "dos.h"

#include <array>
#include <cstring>
#include <map>

#include "../gamemusic/dos_opl.h"
#include "../gamemusic/dos_songs.h"
#include "dos_writes.h"

namespace gamemusic {
namespace {

int le16(const uint8_t* p) { return p[0] | p[1] << 8; }
uint32_t le32(const uint8_t* p) { return uint32_t(le16(p)) | uint32_t(le16(p + 2)) << 16; }
float real(const uint8_t* p) { float f; std::memcpy(&f, p, 4); return f; }

std::vector<uint8_t> readAll(Container& container, const Entry& entry) {
  std::vector<uint8_t> bytes;
  if (entry.size <= 0 || entry.size > (1 << 20)) return bytes;
  auto source = container.open(entry);
  bytes.resize(size_t(entry.size));
  if (!source || !source->read(0, bytes.data(), bytes.size())) bytes.clear();
  return bytes;
}

std::string folderOf(const std::string& path) { const size_t cut = path.rfind('/'); return cut == std::string::npos ? std::string() : lowerCase(path.substr(0, cut + 1)); }
std::string stemOf(const std::string& path) { const std::string low = lowerCase(path); return low.substr(0, low.rfind('.')); }

constexpr const int (&kOperator)[9] = kDosOperator;
using Writes = DosWrites;

// --- AdLib's own driver ------------------------------------------------------------------------------------------------------

using Timbre = std::array<uint8_t, 28>;  // thirteen settings of each operator, then the two wave forms

class Card {
public:
  Card(const char* kind, bool percussion, double range) : out(kind), percussion_(percussion), range_(range) {
    out.put(0x01, 0x20), out.put(0x08, 0), out.put(0xBD, drums_ = percussion ? 0x20 : 0);
    volume_.fill(127), bend_.fill(0), note_.fill(-1);
    if (percussion) pitch(8, 24), pitch(7, 31);
  }
  Writes out;

  void timbre(int voice, const Timbre& t) {
    if (!has(voice)) return;
    const auto send = [&](int op, const uint8_t* s, int wave) {
      out.put(0x20 + op, (s[9] ? 0x80 : 0) | (s[10] ? 0x40 : 0) | (s[5] ? 0x20 : 0) | (s[11] ? 0x10 : 0) | (s[1] & 15));
      out.put(0x60 + op, (s[3] & 15) << 4 | (s[6] & 15));
      out.put(0x80 + op, (s[4] & 15) << 4 | (s[7] & 15));
      out.put(0xE0 + op, wave & 3);
    };
    const auto level = [](const uint8_t* s) { return (s[0] & 3) << 6 | (s[8] & 63); };
    if (percussion_ && voice >= 7) {
      send(drumOp(voice), t.data(), t[26]);
      loud_[size_t(voice)] = level(t.data());
    } else {
      const int op = kOperator[voice];
      send(op, t.data(), t[26]);
      out.put(0x40 + op, level(t.data()));
      send(op + 3, t.data() + 13, t[27]);
      out.put(0xC0 + voice, (t[2] & 7) << 1 | (t[12] ? 0 : 1));
      loud_[size_t(voice)] = level(t.data() + 13);
    }
    loudness(voice);
  }
  void volume(int voice, int value) {
    if (!has(voice) || volume_[size_t(voice)] == value) return;
    volume_[size_t(voice)] = std::clamp(value, 0, 127);
    loudness(voice);
  }
  void off(int voice) {
    if (!has(voice)) return;
    if (percussion_ && voice >= 6) out.put(0xBD, drums_ &= ~(16 >> (voice - 6)));
    else if (block_[size_t(voice)] & 0x20) out.put(0xB0 + voice, block_[size_t(voice)] &= ~0x20);
  }
  void on(int voice, int note) {
    if (!has(voice)) return;
    off(voice);
    note_[size_t(voice)] = note;
    if (percussion_ && voice >= 6) {
      if (voice == 6) pitch(6, note);
      if (voice == 8) pitch(8, note), pitch(7, note + 7);
      out.put(0xBD, drums_ |= 16 >> (voice - 6));
    } else {
      block_[size_t(voice)] |= 0x20;
      pitch(voice, note);
    }
  }
  void range(int notes) { range_ = notes ? notes : 1; }
  void drums(bool on) { percussion_ = on, out.put(0xBD, drums_ = on ? 0x20 : 0); if (on) pitch(8, 24), pitch(7, 31); }
  // -1 to 1
  void bend(int voice, double by) {
    if (!has(voice) || (percussion_ && voice >= 7)) return;
    bend_[size_t(voice)] = by * range_;
    if (note_[size_t(voice)] >= 0) pitch(voice, note_[size_t(voice)]);
  }

private:
  bool has(int voice) const { return voice >= 0 && voice < (percussion_ ? 11 : 9); }
  static int drumOp(int voice) { static constexpr int ops[4] = {0x14, 0x12, 0x15, 0x11}; return ops[voice - 7]; }  // snare, tom, cymbal, hi-hat
  void loudness(int voice) {
    const int own = loud_[size_t(voice)];
    int level = (63 - (own & 63)) * volume_[size_t(voice)];
    level = 63 - (2 * level + 127) / 254;
    out.put(0x40 + (percussion_ && voice >= 7 ? drumOp(voice) : kOperator[voice] + 3), (own & 0xC0) | level);
  }
  void pitch(int voice, int note) {
    const double at = std::clamp(note - 12 + bend_[size_t(voice)], 0.0, 95.99);
    const int octave = int(at / 12), number = std::min(1023, int(std::lround(343.0 * std::pow(2.0, (at - octave * 12) / 12))));
    out.put(0xA0 + voice, number & 255);
    out.put(0xB0 + voice, block_[size_t(voice)] = (block_[size_t(voice)] & 0x20) | octave << 2 | number >> 8);
  }

  bool percussion_;
  double range_;
  int drums_ = 0;
  std::array<int, 11> volume_{}, note_{}, loud_{}, block_{};
  std::array<double, 11> bend_{};
};

void finish(NoteSong& song, double samples) {
  song.length = std::llround(samples);
  if (song.length > 15 * OplSong::kRate) song.loopStart = 0, song.loopEnd = song.length;
}

// .SND: names, then 28 words each.
std::vector<Timbre> soundsOf(const std::vector<uint8_t>& b) {
  std::vector<Timbre> list;
  if (b.size() < 6 + 65) return list;
  const size_t count = size_t(le16(&b[2])), from = size_t(le16(&b[4]));
  if (!count || count > 400 || from != 6 + count * 9 || from + count * 56 > b.size() + 55) return list;
  for (size_t i = 0; i < count; ++i) {
    Timbre t{};
    for (size_t k = 0; k < 28 && from + i * 56 + k * 2 < b.size(); ++k) t[k] = b[from + i * 56 + k * 2];
    list.push_back(t);
  }
  return list;
}

// .BNK: by name.
std::map<std::string, Timbre> bankOf(const std::vector<uint8_t>& b) {
  std::map<std::string, Timbre> list;
  if (b.size() < 28 + 42 || std::memcmp(&b[2], "ADLIB-", 6) != 0) return list;
  const size_t count = size_t(le16(&b[8])), names = le32(&b[12]), data = le32(&b[16]);
  for (size_t i = 0; i < count && names + i * 12 + 12 <= b.size(); ++i) {
    const uint8_t* row = &b[names + i * 12];
    const size_t at = data + size_t(le16(row)) * 30;
    if (at + 30 > b.size()) continue;
    std::string name;
    for (int k = 3; k < 12 && row[k]; ++k) name += char(row[k]);
    Timbre t{};
    std::copy(b.begin() + long(at) + 2, b.begin() + long(at) + 30, t.begin());
    list.emplace(lowerCase(name), t);
  }
  return list;
}

bool isMus(const std::vector<uint8_t>& b) {
  return b.size() > 80 && b[0] == 1 && b[1] == 0 && b[36] && b[37] && b[58] <= 1 && b[59] <= 12 && le16(&b[60]) >= 10 && le16(&b[60]) <= 2000 && size_t(le32(&b[42])) + 70 <= b.size() + 2 && le32(&b[42]) > 8;
}

std::shared_ptr<NoteSong> musSong(const std::vector<uint8_t>& b, const std::vector<Timbre>& sounds) {
  if (!isMus(b) || sounds.empty()) return nullptr;
  Card card("AdLib", b[58] == 1, b[59] ? b[59] : 1);
  const double tempo = le16(&b[60]), beat = b[36];
  double each = 60.0 / (tempo * beat) * OplSong::kRate, at = 0;
  const size_t end = std::min(b.size(), size_t(70) + le32(&b[42]));
  size_t p = 70;
  int status = 0;
  while (p < end) {
    int wait = 0;
    while (p < end && b[p] == 0xF8) wait += 240, ++p;
    if (p >= end) break;
    wait += b[p++];
    at += wait * each;
    if (at > OplSong::kRate * 1200.0) return nullptr;
    card.out.time(at);
    if (p >= end) break;
    if (b[p] >= 0x80) status = b[p++];
    if (status == 0xFC || status < 0x80) break;
    if (status == 0xF0) {
      const size_t from = p;
      while (p < end && b[p] != 0xF7) ++p;
      if (p - from >= 4 && b[from] == 0x7F && b[from + 1] == 0) {
        const double by = b[from + 2] + b[from + 3] / 128.0;
        if (by > 0.05) each = 60.0 / (tempo * by * beat) * OplSong::kRate;
      }
      ++p;
      continue;
    }
    const int voice = status & 15, kind = status >> 4;
    const size_t need = kind == 0xA || kind == 0xC || kind == 0xD ? 1 : 2;
    if (kind == 0xF || p + need > end) break;
    const int x = b[p], y = need == 2 ? b[p + 1] : 0;
    p += need;
    if (kind == 9 && y) card.volume(voice, y), card.on(voice, x);
    else if (kind == 8 || kind == 9) card.off(voice);
    else if (kind == 0xA) card.volume(voice, x);
    else if (kind == 0xC && size_t(x) < sounds.size()) card.timbre(voice, sounds[size_t(x)]);
    else if (kind == 0xE) card.bend(voice, ((x | y << 7) - 0x2000) / 8192.0);
  }
  finish(*card.out.song, at);
  return card.out.song->notes >= 8 ? card.out.song : nullptr;
}

std::shared_ptr<NoteSong> rolSong(const std::vector<uint8_t>& b, const std::map<std::string, Timbre>& bank) {
  if (b.size() < 260 || le16(&b[0]) != 0 || le16(&b[2]) != 4 || bank.empty()) return nullptr;
  const int beat = le16(&b[44]), voices = b[53] ? 9 : 11;
  const double tempo = real(&b[197]);
  if (beat < 1 || beat > 200 || !(tempo > 1 && tempo < 2000)) return nullptr;
  struct Event { int tick, order, voice; double value; const Timbre* timbre; };  // order: instrument, volume, bend, note
  std::vector<Event> events;
  std::vector<std::pair<int, double>> tempos;
  size_t p = 201;
  bool good = true;
  const auto number = [&]() { if (p + 2 > b.size()) { good = false; return 0; } p += 2; return le16(&b[p - 2]); };
  const auto fraction = [&]() { if (p + 4 > b.size()) { good = false; return 0.0; } p += 4; return double(real(&b[p - 4])); };
  for (int i = number(); i > 0 && good; --i) { const int t = number(); tempos.push_back({t, std::clamp(fraction(), 0.01, 10.0)}); }
  int last = 0;
  for (int v = 0; v < voices && good; ++v) {
    p += 15;
    const int total = number();
    for (int t = 0; t < total && good;) {
      const int note = number(), length = number();
      if (length <= 0) return nullptr;
      events.push_back({t, 3, v, double(note), nullptr});
      t += length;
    }
    events.push_back({total, 3, v, 0, nullptr});
    last = std::max(last, total);
    p += 15;
    for (int i = number(); i > 0 && good; --i) {
      const int t = number();
      if (p + 12 > b.size()) return nullptr;
      std::string name;
      for (int k = 0; k < 9 && b[p + size_t(k)]; ++k) name += char(b[p + size_t(k)]);
      p += 12;
      if (const auto found = bank.find(lowerCase(name)); found != bank.end()) events.push_back({t, 0, v, 0, &found->second});
    }
    p += 15;
    for (int i = number(); i > 0 && good; --i) { const int t = number(); events.push_back({t, 1, v, fraction(), nullptr}); }
    p += 15;
    for (int i = number(); i > 0 && good; --i) { const int t = number(); events.push_back({t, 2, v, fraction(), nullptr}); }
  }
  if (!good || !last) return nullptr;
  std::stable_sort(events.begin(), events.end(), [](const Event& x, const Event& y) { return x.tick != y.tick ? x.tick < y.tick : x.voice != y.voice ? x.voice < y.voice : x.order < y.order; });
  Card card("AdLib", voices == 11, 1);
  double at = 0, by = 1;
  int tick = 0;
  size_t next = 0;
  const auto until = [&](int to) {
    while (tick < to) {
      while (next < tempos.size() && tempos[next].first <= tick) by = tempos[next++].second;
      const int stop = next < tempos.size() ? std::min(to, tempos[next].first) : to;
      at += (stop - tick) * 60.0 / (tempo * by * beat) * OplSong::kRate;
      tick = stop;
    }
  };
  for (const Event& e : events) {
    until(e.tick);
    if (at > OplSong::kRate * 1200.0) return nullptr;
    card.out.time(at);
    if (e.order == 0) card.timbre(e.voice, *e.timbre);
    else if (e.order == 1) card.volume(e.voice, int(std::clamp(e.value, 0.0, 1.0) * 127));
    else if (e.order == 2) card.bend(e.voice, std::clamp(e.value - 1, -1.0, 1.0));
    else if (e.value >= 12 && e.value < 128) card.on(e.voice, int(e.value));
    else card.off(e.voice);
  }
  finish(*card.out.song, at);
  return card.out.song->notes >= 8 ? card.out.song : nullptr;
}

// --- AdLib's MIDI songs --------------------------------------------------------------------------------------------------------

std::shared_ptr<NoteSong> adlibMidiSong(const uint8_t* b, size_t size) {
  if (size < 60 || std::memcmp(b, "MThd\0\0\0\6\0\0\0\1", 12) != 0 || std::memcmp(b + 14, "MTrk", 4) != 0) return nullptr;
  static constexpr uint8_t mark[7] = {0xFF, 0x7F, 0x22, 0, 0, 0x3F, 0};
  if (std::search(b + 22, b + size, mark, mark + 7) == b + size) return nullptr;
  const double division = b[12] << 8 | b[13];
  if (division < 1 || division >= 0x8000) return nullptr;
  Card card("MIDI", true, 1);
  bool drums = true;
  std::array<int, 16> loud{};
  double at = 0, each = 0.5 * OplSong::kRate / division;
  const uint8_t *p = b + 22, *end = b + size;
  uint8_t status = 0;
  const auto number = [&] { uint32_t v = 0; for (int i = 0; i < 4 && p < end; ++i) { v = v << 7 | (*p & 127); if (!(*p++ & 128)) break; } return v; };
  while (p < end) {
    at += number() * each;
    if (p >= end || at > OplSong::kRate * 1800.0) break;
    card.out.time(at);
    if (*p == 0xFF) {
      if (end - p < 3) break;
      const uint8_t kind = p[1];
      p += 2;
      const size_t length = number();
      if (kind == 0x2F || length > size_t(end - p)) break;
      if (kind == 0x51 && length == 3) if (const int tempo = p[0] << 16 | p[1] << 8 | p[2]) each = tempo / 1e6 * OplSong::kRate / division;
      if (kind == 0x7F && length >= 6 && p[0] == 0 && p[1] == 0 && p[2] == 0x3F && p[3] == 0) {
        if (p[4] == 1 && length >= 34) {
          Timbre t{};
          std::copy(p + 6, p + 34, t.begin());
          card.timbre(p[5], t);
        } else if (p[4] == 2 && (p[5] != 0) != drums) {
          card.drums(drums = p[5] != 0);
        } else if (p[4] == 3) {
          card.range(p[5]);
        }
      }
      p += length;
      continue;
    }
    if (*p == 0xF0 || *p == 0xF7) { ++p; const size_t length = number(); if (length > size_t(end - p)) break; p += length; continue; }
    if (*p & 128) status = *p++;
    const int kind = status >> 4, voice = status & 15, two = kind != 12 && kind != 13;
    if (kind < 8 || kind == 15 || end - p < 1 + two) break;
    const int a = p[0] & 127, c = two ? p[1] & 127 : 0;
    p += 1 + two;
    const auto volume = [&](int v) { if (loud[size_t(voice)] != v) card.volume(voice, loud[size_t(voice)] = v); };
    if (kind == 8 || (kind == 9 && c == 0)) card.off(voice);
    else if (kind == 9) volume(c), card.on(voice, a);
    else if (kind == 10) volume(c);
    else if (kind == 13) volume(a);
    else if (kind == 14) card.bend(voice, ((c << 7 | a) - 8192) / 8192.0);
  }
  if (card.out.song->notes < 4) return nullptr;
  finish(*card.out.song, at);
  return card.out.song;
}

// --- The HSC tracker ---------------------------------------------------------------------------------------------------------

// 128 instruments of twelve bytes, 51 places of the order, then patterns of 64 rows of nine channels, two bytes each.
std::shared_ptr<NoteSong> hscSong(const std::vector<uint8_t>& b) {
  constexpr size_t kOrder = 128 * 12, kPatterns = kOrder + 51, kPattern = 64 * 9 * 2;
  if (b.size() < kPatterns + kPattern || (b.size() - kPatterns) % kPattern) return nullptr;
  const int count = int((b.size() - kPatterns) / kPattern);
  if (b[kOrder] >= count) return nullptr;
  static constexpr int notes[12] = {363, 385, 408, 432, 458, 485, 514, 544, 577, 611, 647, 686};
  Writes out("HSC");
  int instrument[9] = {}, slide[9] = {}, pitch[9] = {}, block[9] = {}, drums = 0, fade = 0, speed = 2;
  bool six = false;
  const auto sound = [&](int i) { return &b[size_t(i & 127) * 12]; };
  const auto level = [](const uint8_t* s, int k) { return (s[k] ^ (s[k] & 0x40) << 1) & 0xC0; };  // (its key scaling is kept the other way round)
  const auto volume = [&](int c, int carrier, int modulator) {
    const uint8_t* s = sound(instrument[c]);
    out.put(0x43 + kOperator[c], (carrier & 63) | level(s, 2));
    out.put(0x40 + kOperator[c], ((s[8] & 1 ? modulator : s[3]) & 63) | level(s, 3));
  };
  const auto choose = [&](int c, int i) {
    const uint8_t* s = sound(instrument[c] = i & 127);
    const int op = kOperator[c];
    out.put(0xB0 + c, 0), out.put(0xC0 + c, s[8]);
    out.put(0x23 + op, s[0]), out.put(0x20 + op, s[1]), out.put(0x63 + op, s[4]), out.put(0x60 + op, s[5]);
    out.put(0x83 + op, s[6]), out.put(0x80 + op, s[7]), out.put(0xE3 + op, s[9]), out.put(0xE0 + op, s[10]);
    volume(c, s[2], s[3]);
  };
  const auto tune = [&](int c) {
    block[c] = (block[c] & ~3) | ((pitch[c] >> 8) & 3);
    out.put(0xA0 + c, pitch[c] & 255), out.put(0xB0 + c, block[c]);
  };
  out.put(0x01, 0x20), out.put(0x08, 0x80), out.put(0xBD, 0);
  for (int c = 0; c < 9; ++c) choose(c, c);
  constexpr double each = OplSong::kRate / 18.2065;
  std::map<int, double> seen;  // place in the order: when it began
  double at = 0;
  int place = 0, row = 0;
  for (int64_t steps = 0; steps < 200000; ++steps) {
    if (row == 0) {
      int turns = 0;
      while (turns++ < 4 && b[kOrder + size_t(place)] >= 128) place = b[kOrder + size_t(place)] < 0xB2 ? std::min(b[kOrder + size_t(place)] & 127, 50) : 0;
      if (b[kOrder + size_t(place)] >= count) place = 0;
      const auto was = seen.find(place);
      if (was != seen.end()) {
        out.song->length = std::llround(at);
        if (at > 5 * OplSong::kRate) out.song->loopStart = std::llround(was->second), out.song->loopEnd = out.song->length;
        break;
      }
      seen[place] = at;
    }
    if (at > OplSong::kRate * 1200.0) return nullptr;
    out.time(at);
    if (fade) --fade;
    bool leave = false;
    int jump = -1;
    const uint8_t* cell = &b[kPatterns + size_t(b[kOrder + size_t(place)]) * kPattern + size_t(row) * 18];
    for (int c = 0; c < 9; ++c, cell += 2) {
      int note = cell[0];
      const int effect = cell[1], x = effect & 15;
      if (note & 128) { choose(c, effect); continue; }
      const uint8_t* s = sound(instrument[c]);
      if (note) slide[c] = 0;
      switch (effect >> 4) {
        case 0:
          if (x == 1) leave = true;
          if (x == 3) fade = 31;
          if (x == 5) six = true;
          if (x == 6) six = false;
          break;
        case 1: pitch[c] += x, slide[c] += x; if (!note) tune(c); break;
        case 2: pitch[c] -= x, slide[c] -= x; if (!note) tune(c); break;
        case 6: out.put(0xC0 + c, (s[8] & 1) | x << 1); break;
        case 0xA: out.put(0x43 + kOperator[c], x << 2 | level(s, 2)); break;
        case 0xB: out.put(0x40 + kOperator[c], x << 2 | level(s, 3)); break;
        case 0xC:
          out.put(0x43 + kOperator[c], x << 2 | level(s, 2));
          if (s[8] & 1) out.put(0x40 + kOperator[c], x << 2 | level(s, 3));
          break;
        case 0xD: leave = true, jump = x; break;
        case 0xF: speed = x + 1; break;
      }
      if (fade) volume(c, fade * 2, fade * 2);
      if (!note) continue;
      --note;
      if (note == 126 || (note / 12) & ~7) { out.put(0xB0 + c, block[c] &= ~32); continue; }
      pitch[c] = notes[note % 12] + (s[11] >> 4) + slide[c];
      out.put(0xB0 + c, 0);
      block[c] = (note / 12) << 2 | (six && c >= 6 ? 0 : 32);
      tune(c);
      if (six && c >= 6) {
        static constexpr int bit[3] = {16, 1, 2};
        out.put(0xBD, drums & ~bit[c - 6]);
        out.put(0xBD, drums |= 32 | bit[c - 6]);
      }
    }
    at += each * speed;
    if (leave) row = 0, place = jump >= 0 ? jump + 1 : place + 1;
    else if (++row == 64) row = 0, ++place;
    if (place > 50) place = 0;
  }
  return out.song->length && out.song->notes >= 8 ? out.song : nullptr;
}

// --- MicroProse's collections --------------------------------------------------------------------------------------------------

// Places and lengths; at each place a name with its length before it, then the song.
std::vector<std::pair<std::string, std::vector<uint8_t>>> catalogue(const std::vector<uint8_t>& b) {
  std::vector<std::pair<std::string, std::vector<uint8_t>>> list;
  if (b.size() < 64) return list;
  const size_t first = le32(b.data());
  if (first % 8 || first < 8 || first > 2048 || first >= b.size()) return list;
  for (size_t i = 0; i < first / 8; ++i) {
    const size_t at = le32(&b[i * 8]), size = le32(&b[i * 8 + 4]);
    if (at < first || at + 1 > b.size() || at + 1 + b[at] + size > b.size() + 1) return {};
    const size_t from = at + 1 + b[at];
    std::string name;
    for (size_t k = at + 1; k < from && b[k]; ++k) if (b[k] >= 32 && b[k] < 127) name += char(b[k]);
    list.push_back({name, std::vector<uint8_t>(b.begin() + long(from), b.begin() + long(std::min(b.size(), from + size)))});
  }
  return list;
}

// Pieces that the tracks call, then the tracks, one a channel. General MIDI with a few meanings of its own.
std::shared_ptr<NoteSong> catalogueSong(const std::vector<uint8_t>& b) {
  if (b.size() < 16 || b[0] < 20) return nullptr;
  std::vector<size_t> parts;
  std::vector<std::pair<int, size_t>> tracks;
  size_t p = 2;
  for (int i = 0; i < b[1]; ++i) {
    if (p + 4 > b.size() || le16(&b[p]) < 5) return nullptr;
    parts.push_back(p + 4), p += size_t(le16(&b[p]));
  }
  if (p >= b.size() || b[p] == 0 || b[p] > 16) return nullptr;
  const int count = b[p++];
  for (int i = 0; i < count; ++i) {
    if (p + 5 > b.size() || b[p] > 15 || le16(&b[p + 1]) < 5) return nullptr;
    tracks.push_back({b[p], p + 5}), p += 1 + size_t(le16(&b[p + 1]));
  }
  if (p > b.size() + 1) return nullptr;
  auto song = std::make_shared<NoteSong>();
  song->kind = "MicroProse";
  const double each = OplSong::kRate / (b[0] * 0.4);
  int64_t last = 0, round = -1;
  for (const auto& [channel, from] : tracks) {
    size_t q = from, back = 0;
    int64_t tick = 0;
    int status = 0;
    bool bad = false;
    const auto next = [&]() { if (q >= b.size()) { bad = true; return 0; } return int(b[q++]); };
    const auto wait = [&]() { int v = 0; for (int i = 0; i < 4; ++i) { const int c = next(); v = v << 7 | (c & 127); if (c < 128) break; } tick += v; };
    wait();
    for (int64_t steps = 0; !bad && steps < 200000 && tick < 100000; ++steps) {
      int x = next();
      if (x == 0xFE) {
        const size_t part = size_t(next());
        if (part >= parts.size()) return nullptr;
        back = q, q = parts[part];
        wait();
        continue;
      }
      if (x == 0xFD) { if (!back) break; q = back, back = 0; wait(); continue; }
      if (x == 0xFF) break;
      if (x >= 0x80) status = x, x = next();
      const int kind = status >> 4;
      if (kind < 8 || kind > 14) return nullptr;
      const int y = kind == 12 || kind == 13 ? 0 : next();
      const NoteEvent at{int64_t(std::llround(double(tick) * each)), 0, uint8_t(channel), uint8_t(x & 127), uint8_t(y & 127)};
      const auto put = [&](int what, int value) { NoteEvent e = at; e.kind = uint8_t(what), e.b = uint8_t(value); song->events.push_back(e); };
      if (kind == 8 || kind == 9) {
        if (y) ++song->notes, put(9, std::max(1, (y & 127) * (channel == 9 ? 80 : 100) / 128));
        else put(8, 0);
      } else if (kind == 11) {
        if (x != 0 && x != 0x7E && x != 0x5B) put(11, y);
      } else if (kind == 12) {
        if (x == 0x7E) { round = tick; break; }  // (here the song begins again)
        NoteEvent e = at;
        e.kind = 12, e.a = uint8_t(x == 0x57 || x == 0x3F ? 0x3E : x);
        song->events.push_back(e);
      } else if (kind == 14) {
        put(14, y);
      }
      wait();
    }
    last = std::max(last, tick);
  }
  std::stable_sort(song->events.begin(), song->events.end(), [](const NoteEvent& x, const NoteEvent& y) { return x.at < y.at; });
  song->length = std::llround(double(round > 0 ? round : last) * each);
  if (round > 0) song->loopStart = 0, song->loopEnd = song->length;
  return song->notes >= 8 ? song : nullptr;
}

// --- Finding what belongs to a song --------------------------------------------------------------------------------------------

// (Places and lengths as well, but the songs begin right there.)
std::pair<size_t, size_t> adlibPlace(const std::vector<uint8_t>& b, int number) {
  if (b.size() < 64 || number < 0) return {0, 0};
  const size_t first = le32(b.data()), i = size_t(number) * 8;
  if (first % 8 || first < 8 || first > 1024 || i + 8 > first || first >= b.size()) return {0, 0};
  const size_t at = le32(&b[i]), size = le32(&b[i + 4]);
  return at < first || at >= b.size() ? std::pair<size_t, size_t>(0, 0) : std::pair<size_t, size_t>(at, std::min(size + 32, b.size() - at));
}

std::shared_ptr<NoteSong> songOf(Container& container, const Entry& entry, int number = 0) {
  const std::string kind = extensionOf(entry.path), folder = folderOf(entry.path), stem = stemOf(entry.path);
  const auto bytes = readAll(container, entry);
  if (kind == "cat" && lowerCase(entry.path.substr(entry.path.rfind('/') + 1)) != "gm.cat") {
    const auto place = adlibPlace(bytes, number);
    return place.second ? microproseSong(bytes.data() + place.first, place.second) : nullptr;
  }
  if (kind == "cat") {
    const auto list = catalogue(bytes);
    return number >= 0 && size_t(number) < list.size() ? catalogueSong(list[size_t(number)].second) : nullptr;
  }
  if (kind == "hsc") return hscSong(bytes);
  if (dosChipParts(kind, bytes)) return dosChipSong(kind, bytes, size_t(std::max(number, 0)));
  if (kind == "mus" ? !isMus(bytes) : bytes.size() < 260) return nullptr;
  // (The song's own instruments, or those of its folder.)
  const auto near = [&](const char* ending) {
    std::vector<const Entry*> list;
    for (const Entry& e : container.files()) {
      if (extensionOf(e.path) != ending || folderOf(e.path) != folder) continue;
      if (stemOf(e.path) == stem) list.insert(list.begin(), &e);
      else list.push_back(&e);
    }
    if (list.empty()) for (const Entry& e : container.files()) if (extensionOf(e.path) == ending) list.push_back(&e);
    return list;
  };
  if (kind == "mus") {
    for (const char* ending : {"snd", "tim", "tbr"})
      for (const Entry* e : near(ending)) if (const auto sounds = soundsOf(readAll(container, *e)); !sounds.empty()) return musSong(bytes, sounds);
    return nullptr;
  }
  std::map<std::string, Timbre> bank;
  for (const Entry* e : near("bnk")) bank.merge(bankOf(readAll(container, *e)));
  return rolSong(bytes, bank);
}

} // namespace

std::shared_ptr<NoteSong> adlibMidi(const uint8_t* bytes, size_t size) { return adlibMidiSong(bytes, size); }

static bool isGeneral(const std::string& path) { return lowerCase(path.substr(path.rfind('/') + 1)) == "gm.cat"; }
static bool isCatalogue(const std::string& name) { return name == "gm.cat" || name == "adlib.cat" || name == "bmusic.cat"; }

bool dosAdlib(const std::string& path) {
  const std::string kind = extensionOf(path);
  return kind == "rol" || kind == "hsc" || kind == "mus" || kind == "m" || (kind == "cat" && isCatalogue(lowerCase(path.substr(path.rfind('/') + 1))));
}

std::vector<DosSong> dosAdlibSongs(Container& container, const Entry& entry) {
  std::vector<DosSong> songs;
  const std::string kind = extensionOf(entry.path);
  const bool general = isGeneral(entry.path);
  auto list = kind == "cat" && general ? catalogue(readAll(container, entry)) : std::vector<std::pair<std::string, std::vector<uint8_t>>>(1);
  if (kind == "cat" && !general) {
    const auto b = readAll(container, entry);
    size_t n = 0;
    while (n < 128 && adlibPlace(b, int(n)).second) ++n;
    list.resize(std::max<size_t>(1, n));
  }
  if (kind == "mus" || kind == "m") list.resize(std::max<size_t>(1, dosChipParts(kind, readAll(container, entry))));
  for (size_t i = 0; i < list.size(); ++i) {
    const auto notes = songOf(container, entry, int(i));
    if (!notes) continue;
    DosSong song;
    song.number = int(i), song.parts = int(list.size()), song.title = list[i].first;
    const bool round = notes->loopEnd > notes->loopStart && notes->loopStart >= 0;
    song.kind = notes->kind, song.file = entry.path, song.notes = notes->notes, song.tune = dosTune(*notes);
    song.seconds = double(notes->length) / OplSong::kRate, song.loop = round ? double(notes->loopStart) / OplSong::kRate : -1;
    songs.push_back(song);
  }
  return songs;
}

std::unique_ptr<PackPlayer> openDosAdlib(Container& container, const Entry& entry, int number, bool forever, bool quick) {
  const auto notes = songOf(container, entry, number);
  if (!notes) return nullptr;
  const bool round = notes->loopEnd > notes->loopStart && notes->loopStart >= 0;
  const double seconds = double(notes->length) / OplSong::kRate, loop = round ? double(notes->loopStart) / OplSong::kRate : -1;
  return std::make_unique<SongPlayer<OplSong>>(std::make_unique<OplSong>(notes, plainBank(), quick || std::getenv("DOSQUICK")), seconds, loop, forever);
}

} // namespace gamemusic
