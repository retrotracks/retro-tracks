// DOS songs that lie packed in their files: Origin's (Wing Commander, Ultima VI), Dynamix's, Golden Axe's, Interplay's
// (Star Trek), Warcraft's archive, Little Big Adventure's, files packed with DIET (Prehistorik 2); HMI's older songs (The
// Lemmings Chronicles), whose tracks have shorter heads; and two kinds of songs rewritten as MIDI: IFF ones (the Excalibur
// games, Conan) and Rage's (Power Drive, Striker '95).
// Then two makers' own songs for the sound card's chip: Origin's (Ultima VI, Times of Lore) and the Loudness system's
// (Tyrian), both worked out once as the register writes the card would have got.
#include "dos.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstring>

#include "../gamemusic/diet.h"
#include "../gamemusic/dos_opl.h"
#include "dos_writes.h"

namespace gamemusic {

namespace {

using Bytes = std::vector<uint8_t>;

int le16(const uint8_t* p) { return p[0] | p[1] << 8; }
uint32_t le32(const uint8_t* p) { return uint32_t(le16(p)) | uint32_t(le16(p + 2)) << 16; }

// --- Unpacking ---------------------------------------------------------------------------------------------------------------

// LZW, codes of 9 to 12 bits, low bits first. `first`: the first code of the dictionary (258: 257 ends the data).
// `want`: how much there is; 0 = until the data ends.
Bytes unLzw(const uint8_t* in, size_t size, size_t want, int first) {
  constexpr size_t kMost = 4 << 20;
  if (want > kMost) return {};
  Bytes out;
  std::vector<std::pair<uint16_t, uint8_t>> links(4097);
  Bytes word;
  uint32_t bits = 0;
  int have = 0, width = 9, next = first, old = -1;
  uint8_t head = 0;
  size_t p = 0;
  while (want ? out.size() < want : out.size() < kMost) {
    while (have < width && p < size) bits |= uint32_t(in[p++]) << have, have += 8;
    if (have < width) break;
    const int code = int(bits & ((1u << width) - 1));
    bits >>= width, have -= width;
    if (code == 256) { width = 9, next = first, old = -1; continue; }
    if (first == 258 && code == 257) break;
    if (old < 0) {
      if (code > 255) break;
      out.push_back(head = uint8_t(old = code));
      continue;
    }
    if (code > next || (code == next && next > 4095)) break;
    word.clear();
    int c = code;
    if (code == next) word.push_back(head), c = old;
    while (c > 255) word.push_back(links[size_t(c)].second), c = links[size_t(c)].first;
    word.push_back(head = uint8_t(c));
    out.insert(out.end(), word.rbegin(), word.rend());
    if (next < 4096) {
      links[size_t(next)] = {uint16_t(old), head};
      if (++next == (1 << width) && width < 12) ++width;
    }
    old = code;
  }
  if (want && out.size() < want) return {};
  if (want) out.resize(want);
  return out;
}

// As ARC did: 0x90 and a count stand for the byte before it, that many times in all; a count of nothing for 0x90 itself.
Bytes unRepeat(const Bytes& in) {
  Bytes out;
  for (size_t i = 0; i < in.size() && out.size() < (4 << 20); ++i) {
    if (in[i] != 0x90 || i + 1 >= in.size()) { out.push_back(in[i]); continue; }
    const int count = in[++i];
    if (count == 0) out.push_back(0x90);
    else if (!out.empty()) out.insert(out.end(), size_t(count - 1), uint8_t(out.back()));
  }
  return out;
}

// Runs of what went before, told by a bit each. Interplay's: how far back, 12 bits, and the length less 3.
Bytes unRuns(const uint8_t* in, size_t size) {
  Bytes out;
  for (size_t p = 0; p < size;) {
    const uint8_t flags = in[p++];
    for (int i = 0; i < 8 && p < size; ++i) {
      if (flags >> i & 1) { out.push_back(in[p++]); continue; }
      if (p + 2 > size) return out;
      const int w = le16(in + p), back = w >> 4;
      p += 2;
      if (out.size() > (4 << 20)) return {};
      for (int k = (w & 15) + 3; k > 0; --k) out.push_back(back && size_t(back) <= out.size() ? out[out.size() - size_t(back)] : 0);
    }
  }
  return out;
}

// Blue Byte's ("TPWM"): the highest bit first, and how far back in 12 bits around the length less 3.
Bytes unTpwm(const uint8_t* in, size_t size, size_t want) {
  Bytes out;
  for (size_t p = 0; p < size && out.size() < want;) {
    const uint8_t flags = in[p++];
    for (int i = 7; i >= 0 && p < size && out.size() < want; --i) {
      if (!(flags >> i & 1)) { out.push_back(in[p++]); continue; }
      if (p + 2 > size) return {};
      const size_t back = size_t(in[p] & 0xF0) << 4 | in[p + 1];
      if (!back || back > out.size()) return {};
      for (int k = (in[p] & 15) + 3; k > 0 && out.size() < want; --k) out.push_back(out[out.size() - back]);
      p += 2;
    }
  }
  return out.size() == want ? out : Bytes();
}

// Blizzard's: a place in a ring of 4096 bytes, and the length less 3.
Bytes unRing(const uint8_t* in, size_t size, size_t want) {
  Bytes out;
  std::array<uint8_t, 4096> ring{};
  size_t r = 0;
  const auto put = [&](uint8_t v) { out.push_back(ring[r] = v), r = (r + 1) & 4095; };
  for (size_t p = 0; p < size && out.size() < want;) {
    const uint8_t flags = in[p++];
    for (int i = 0; i < 8 && p < size && out.size() < want; ++i) {
      if (flags >> i & 1) { put(in[p++]); continue; }
      if (p + 2 > size) return {};
      const int w = le16(in + p);
      p += 2;
      size_t q = size_t(w & 4095);
      for (int k = (w >> 12) + 3; k > 0 && out.size() < want; --k) put(ring[q]), q = (q + 1) & 4095;
    }
  }
  return out.size() == want ? out : Bytes();
}

bool begins(const Bytes& b, const char* with) { return b.size() >= std::strlen(with) && std::memcmp(b.data(), with, std::strlen(with)) == 0; }

// The older songs of HMI, written as the newer ones are.
Bytes newerHmi(const uint8_t* b, size_t size) {
  if (size < 0x200) return {};
  const int tracks = le16(b + 0x1A), beats = le16(b + 0x1E);
  if (tracks < 1 || tracks > 64 || beats < 20 || beats > 1000) return {};
  Bytes out(0x308);
  std::memcpy(out.data(), "HMIMIDIP", 8);
  out[0x30] = uint8_t(tracks), out[0x38] = uint8_t(beats), out[0x39] = uint8_t(beats >> 8);
  size_t at = 0x186;
  for (int i = 0; i < tracks; ++i) {
    if (at + 6 > size) return {};
    const uint32_t length = uint32_t(le16(b + at + 2));
    if (le16(b + at) != i || length < 6 || length > size - at) return {};
    const uint32_t whole = length + 6;
    for (const uint32_t v : {uint32_t(i), whole, uint32_t(i)}) for (int k = 0; k < 4; ++k) out.push_back(uint8_t(v >> (8 * k)));
    out.insert(out.end(), b + at + 6, b + at + length);
    at += length;
  }
  return out;
}

struct Packed { size_t at = 0, size = 0, want = 0; int way = 0; };  // way: 0 as it is, 1 LZW, 2 LZW with an end, 3 runs, 4 ring, 5 HMI's older, 6 LZW over repeats, 7 Blue Byte's,
// 8 DIET, 9 and 10 Little Big Adventure's two, 11 Synergistic's IFF songs, 12 Rage's own songs, 13 PKWARE's library, 14 Access Software's LZW,
// 15 Sherlock Holmes

// Where the packed songs of a file lie. By their looks, for the few endings that such files have.
// PKWARE's library ("implode"): a byte for whether plain bytes are coded, one for how far back it can reach, then bits, the
// lowest first; all codes are written upside down.
struct Codes {
  std::array<int, 16> count{};
  std::vector<int> symbols;
  Codes(std::initializer_list<int> runs) {  // (each: a length, and how many times more in the upper half)
    std::vector<int> lengths;
    for (const int r : runs) lengths.insert(lengths.end(), size_t(r >> 4) + 1, r & 15);
    for (const int l : lengths) ++count[size_t(l)];
    std::array<int, 17> at{};
    for (size_t i = 1; i < 16; ++i) at[i + 1] = at[i] + count[i];
    symbols.resize(lengths.size());
    for (size_t i = 0; i < lengths.size(); ++i) symbols[size_t(at[size_t(lengths[i])]++)] = int(i);
  }
};

Bytes unImplode(const uint8_t* in, size_t size, size_t most) {
  static const Codes plain{11, 124, 8, 7, 28, 7, 188, 13, 76, 4, 10, 8, 12, 10, 12, 10, 8, 23, 8, 9, 7, 6, 7, 8, 7, 6, 55, 8, 23, 24, 12, 11, 7, 9, 11, 12, 6, 7, 22, 5, 7, 24, 6, 11, 9, 6, 7, 22, 7, 11, 38, 7, 9, 8, 25, 11, 8, 11, 9, 12, 8, 12, 5, 38, 5, 38, 5, 11, 7, 5, 6, 21, 6, 10, 53, 8, 7, 24, 10, 27, 44, 253, 253, 253, 252, 252, 252, 13, 12, 45, 12, 45, 12, 61, 12, 45, 44, 173};
  static const Codes lengths{2, 35, 36, 53, 38, 23}, places{2, 20, 53, 230, 247, 151, 248};
  static const int base[] = {3, 2, 4, 5, 6, 7, 8, 9, 10, 12, 16, 24, 40, 72, 136, 264}, extra[] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 2, 3, 4, 5, 6, 7, 8};
  if (size < 4 || in[0] > 1 || in[1] < 4 || in[1] > 6) return {};
  Bytes out;
  size_t p = 2;
  uint32_t held = 0;
  int have = 0;
  bool over = false;
  const auto bits = [&](int n) -> int {
    while (have < n) { if (p >= size) { over = true; return 0; } held |= uint32_t(in[p++]) << have, have += 8; }
    const int v = int(held & ((1u << n) - 1));
    held >>= n, have -= n;
    return v;
  };
  const auto code = [&](const Codes& t) -> int {
    int v = 0, first = 0, index = 0;
    for (size_t l = 1; l < 14 && !over; ++l) {
      v |= bits(1) ^ 1;
      if (v < first + t.count[l]) return t.symbols[size_t(index + v - first)];
      index += t.count[l], first = (first + t.count[l]) << 1, v <<= 1;
    }
    over = true;
    return 0;
  };
  while (!over && out.size() < most) {
    if (!bits(1)) { out.push_back(uint8_t(in[0] ? code(plain) : bits(8))); continue; }
    const int s = code(lengths), length = base[s] + bits(extra[s]);
    if (length == 519) return over ? Bytes() : out;
    const int low = length == 2 ? 2 : in[1];
    const int high = code(places);
    const size_t back = (size_t(high) << low) + size_t(bits(low)) + 1;
    if (over || back > out.size()) return {};
    for (int k = 0; k < length; ++k) out.push_back(out[out.size() - back]);
  }
  return {};
}

// What went before, told by a bit each, the lowest first (1: a byte as it stands): `lengths` bits of the word for the
// length, less `least`, the others for how far back, less `nearest`.
Bytes unWords(const uint8_t* in, size_t size, size_t want, int lengths, int least, int nearest) {
  Bytes out;
  for (size_t p = 0; p < size && out.size() < want;) {
    const uint8_t flags = in[p++];
    for (int i = 0; i < 8 && p < size && out.size() < want; ++i) {
      if (flags >> i & 1) { out.push_back(in[p++]); continue; }
      if (p + 2 > size) return {};
      const int w = le16(in + p);
      p += 2;
      const size_t back = size_t((w >> lengths) + nearest);
      if (!back || back > out.size()) return {};
      for (int k = (w & ((1 << lengths) - 1)) + least; k > 0 && out.size() < want; --k) out.push_back(out[out.size() - back]);
    }
  }
  return out.size() == want ? out : Bytes();
}

// --- Songs rewritten as MIDI ---------------------------------------------------------------------------------------------------

class MidiOut {
public:
  void put(int64_t tick, int order, std::initializer_list<int> bytes) {
    Event e{tick, order, events_.size(), {}};
    for (const int x : bytes) e.bytes.push_back(uint8_t(x));
    events_.push_back(std::move(e));
  }
  void note(int64_t tick, int64_t length, int channel, int key, int hard) {
    put(tick, 2, {0x90 | channel, key & 127, std::clamp(hard, 1, 127)});
    put(tick + std::max<int64_t>(length, 1), 0, {0x80 | channel, key & 127, 0});
  }
  void tempo(int64_t tick, double beats) {
    const int each = int(60000000.0 / std::max(beats, 4.0));
    put(tick, 1, {0xFF, 0x51, 3, each >> 16 & 255, each >> 8 & 255, each & 255});
  }
  void text(const std::string& title) {  // (its name: the first thing in the track)
    Event e{0, -1, 0, {0xFF, 3, uint8_t(title.size())}};
    e.bytes.insert(e.bytes.end(), title.begin(), title.end());
    events_.push_back(std::move(e));
  }
  Bytes file(int perBeat) {
    std::sort(events_.begin(), events_.end(), [](const Event& a, const Event& b) { return a.tick != b.tick ? a.tick < b.tick : a.order != b.order ? a.order < b.order : a.at < b.at; });
    Bytes track;
    int64_t last = 0;
    for (const Event& e : events_) {
      const auto wait = uint32_t(std::clamp<int64_t>(e.tick - last, 0, 0xFFFFFFF));
      for (int s = 21; s > 0; s -= 7) if (wait >> s) track.push_back(uint8_t(128 | (wait >> s & 127)));
      track.push_back(uint8_t(wait & 127));
      track.insert(track.end(), e.bytes.begin(), e.bytes.end());
      last = e.tick;
    }
    track.insert(track.end(), {0, 0xFF, 0x2F, 0});
    const size_t n = track.size();
    Bytes all = {'M', 'T', 'h', 'd', 0, 0, 0, 6, 0, 0, 0, 1, uint8_t(perBeat >> 8), uint8_t(perBeat), 'M', 'T', 'r', 'k', uint8_t(n >> 24), uint8_t(n >> 16), uint8_t(n >> 8), uint8_t(n)};
    all.insert(all.end(), track.begin(), track.end());
    return all;
  }

private:
  struct Event { int64_t tick; int order; size_t at; Bytes bytes; };
  std::vector<Event> events_;
};

// An IFF song (SMUS): a track for each voice, every event two bytes. Its instruments are only names.
Bytes smusMidi(const Bytes& b) {
  const auto be32 = [&](size_t p) { return size_t(b[p]) << 24 | size_t(b[p + 1]) << 16 | size_t(b[p + 2]) << 8 | b[p + 3]; };
  if (b.size() < 24 || std::memcmp(b.data(), "FORM", 4) != 0 || std::memcmp(&b[8], "SMUS", 4) != 0) return {};
  constexpr int kBeat = 6720;  // (a beat that goes by 3, 5 and 7, and by 32)
  static const std::pair<const char*, int> sounds[] = {{"tptvib", 56}, {"trumpet", 56}, {"vocflute", 53}, {"flute", 73}, {"clarinet", 71}, {"mclar", 71}, {"pclar", 71}, {"strings", 48}, {"lstrings", 48},
    {"guit", 24}, {"horn", 60}, {"vib", 11}, {"sax", 65}, {"choir", 52}, {"harmon", 22}, {"bass", 32}, {"organ", 19}, {"fiddle", 40}, {"tomdrum", 117}, {"boom", 116}, {"snare", -1}};
  std::array<int, 256> programs{};
  MidiOut out;
  int track = 0;
  std::string title;
  for (size_t p = 12; p + 8 <= b.size();) {
    const size_t n = be32(p + 4);
    if (!n || p + 8 + n > b.size()) break;
    const uint8_t* d = &b[p + 8];
    if (std::memcmp(&b[p], "SHDR", 4) == 0 && n >= 4) out.tempo(0, (d[0] << 8 | d[1]) / 128.0);
    else if (std::memcmp(&b[p], "NAME", 4) == 0) { for (size_t i = 0; i < n && i < 40 && d[i] >= 32 && d[i] < 127; ++i) title += char(d[i]); }
    else if (std::memcmp(&b[p], "INS1", 4) == 0 && n > 4) {
      std::string name;
      for (size_t i = 4; i < n && d[i]; ++i) name += char(std::tolower(d[i]));
      for (const auto& [with, sound] : sounds) if (name.rfind(with, 0) == 0) { programs[d[0]] = sound; break; }
    } else if (std::memcmp(&b[p], "TRAK", 4) == 0) {
      const int channel = track % 15 < 9 ? track % 15 : track % 15 + 1;
      ++track;
      int64_t tick = 0;
      int loud = 100, sound = 0;
      std::map<int, std::pair<int64_t, int64_t>> tied;  // key: from, to
      for (size_t i = 0; i + 2 <= n; i += 2) {
        const int what = d[i], v = d[i + 1];
        if (what <= 128) {
          static const int parts[] = {1, 1, 3, 2, 5, 4, 7, 6};
          int64_t length = (kBeat * 4) >> (v & 7);
          if (v & 8) length += length / 2;
          length = length * parts[(v >> 4 & 3) * 2 + 1] / parts[(v >> 4 & 3) * 2];
          if (what < 128) {
            int64_t from = tick;
            if (const auto t = tied.find(what); t != tied.end()) { if (t->second.second == tick) from = t->second.first; tied.erase(t); }
            if (v & 64) tied[what] = {from, tick + length};
            else out.note(from, tick + length - from - std::min<int64_t>(length / 16, kBeat / 32), sound < 0 ? 9 : channel, sound < 0 ? 38 : what, loud);
          }
          if (what == 128 || !(v & 128)) tick += length;
        } else if (what == 129) { sound = programs[size_t(v)]; if (sound >= 0) out.put(tick, 1, {0xC0 | channel, sound}); }
        else if (what == 132) loud = std::clamp(v, 1, 127);
        else if (what == 136 && v) out.tempo(tick, v);
      }
    }
    p += 8 + n + (n & 1);
  }
  if (const size_t dot = title.rfind('.'); dot != std::string::npos && dot + 5 > title.size()) title.resize(dot);
  if (!title.empty()) out.text(title);
  return track ? out.file(kBeat) : Bytes();
}

// Rage's: a head with the place of the list of tracks; notes with their lengths, commands from 0x80, waits in between.
Bytes rageMidi(const uint8_t* b, size_t size) {
  if (size < 32 || b[0] != 1) return {};
  const size_t list = size_t(le16(b + 1));
  if (list + 7 > size || list < 8 || size - list > 90 || (size - list) % 2 == 0) return {};
  const int perBeat = b[list + 2], beats = b[list + 3];
  if (perBeat < 24 || beats < 30 || le16(b + list + 5) != 3) return {};
  MidiOut out;
  out.tempo(0, beats);
  int64_t loopFrom = -1, longest = 0;
  bool loops = false;
  int notes = 0;
  for (size_t t = list + 5; t + 2 <= size; t += 2) {
    size_t p = size_t(le16(b + t));
    if (p >= list) return {};
    if (b[p++] == 1) while (p < list && b[p++]) {}
    int channel = 0;
    bool drums = false;
    int64_t tick = 0;
    std::map<int, std::pair<int64_t, int>> held;
    const auto number = [&] { int64_t v = 0; while (p < list) { const int c = b[p++]; v = v << 7 | (c & 127); if (c < 128) break; } return v; };
    for (bool on = true; on && p < list;) {
      const int c = b[p++], into = drums ? 9 : channel;
      if (c < 128) {
        const int hard = p < list ? b[p++] : 0;
        const int64_t length = number();
        if (hard > 127) return {};
        if (length) out.note(tick, length, into, c, hard);
        else held[c] = {tick, hard};
        tick += length, ++notes;
        continue;
      }
      if (c < 0x90) { channel = c & 15, tick += number(); continue; }
      switch (c) {
        case 0x90: {
          const int key = p < list ? b[p++] : 0;
          if (const auto h = held.find(key); h != held.end()) out.note(h->second.first, tick - h->second.first, into, key, h->second.second), held.erase(h);
          tick += number();
          break;
        }
        case 0x91: on = false; break;
        case 0x98: on = false, loops = true; break;
        case 0x99: tick += number(); break;
        case 0x9C: if (loopFrom < 0 || tick < loopFrom) loopFrom = tick; tick += number(); break;
        case 0x9D: if (p + 2 <= list) out.put(tick, 1, {0xB0 | into, b[p] & 127, b[p + 1] & 127}), p += 2; tick += number(); break;
        case 0x92: case 0x95: case 0x96: case 0x97: case 0x9B: {
          const int v = p < list ? b[p++] & 127 : 0;
          if (c == 0x97) drums = v >= 64;
          else if (c == 0x92) out.put(tick, 1, {0xC0 | into, v});
          else if (c == 0x9B) out.put(tick, 1, {0xE0 | into, 0, v});
          else out.put(tick, 1, {0xB0 | into, c == 0x95 ? 10 : 7, v});
          tick += number();
          break;
        }
        default: return {};
      }
    }
    for (const auto& [key, h] : held) if (tick > h.first) out.note(h.first, tick - h.first, drums ? 9 : channel, key, h.second);
    longest = std::max(longest, tick);
  }
  if (!notes) return {};
  if (loops) out.put(std::max<int64_t>(loopFrom, 0), 1, {0xB0, 116, 0}), out.put(longest, 3, {0xB0, 117, 127});
  return out.file(perBeat);
}

// Electronic Arts' Sherlock Holmes: "            ", a table of 16 bits' size, then MIDI events with one byte of waiting before each but
// the first (F8: 240 steps and more to come), 60 steps a second; FC ends it.
Bytes holmesMidi(const uint8_t* b, size_t size) {
  if (size < 32 || std::memcmp(b, "            ", 12) != 0) return {};
  size_t p = 12 + size_t(le16(b + 12));
  MidiOut out;
  out.tempo(0, 60);
  int64_t tick = 0;
  int notes = 0;
  for (bool first = true; p < size; first = false) {
    if (!first) { while (p < size && b[p] == 0xF8) tick += 240, ++p; if (p < size) tick += b[p++]; }
    if (p >= size || b[p] < 0x80) break;
    const int c = b[p++], kind = c >> 4;
    if (kind == 15) break;
    if (kind == 12 || kind == 13) { if (p < size) out.put(tick, 1, {c, b[p++] & 127}); continue; }
    if (p + 2 > size) break;
    out.put(tick, kind == 9 && b[p + 1] ? 2 : kind == 8 || kind == 9 ? 0 : 1, {c, b[p] & 127, b[p + 1] & 127});
    notes += kind == 9 && b[p + 1], p += 2;
  }
  return notes < 8 ? Bytes() : out.file(60);
}

// Martian Memorandum: "BEmd", steps a beat, how long the events are and then the waits (16 bits each: F8 among the events takes the
// next one), a name of six letters; FF 51 gives the length of a step in millionths of a second.
Bytes bemdMidi(const Bytes& b) {
  if (b.size() < 24 || std::memcmp(b.data(), "BEmd", 4) != 0) return {};
  const int perBeat = le16(&b[4]);
  const size_t end = size_t(le16(&b[6])), waits = size_t(le16(&b[8]));
  if (perBeat < 24 || end + waits > b.size() || end < 24) return {};
  MidiOut out;
  int64_t tick = 0;
  int notes = 0;
  size_t w = end;
  for (size_t p = 16; p < end;) {
    const int c = b[p++], kind = c >> 4;
    if (c == 0xF8) { if (w + 2 > end + waits) break; tick += le16(&b[w]), w += 2; continue; }
    if (c == 0xFF && p + 3 <= end && b[p] == 0x51) { out.tempo(tick, 60000000.0 / std::max(1.0, double(le16(&b[p + 1])) * perBeat)), p += 3; continue; }
    if (kind < 8 || kind == 15) break;
    if (kind == 12 || kind == 13) { if (p < end) out.put(tick, 1, {c, b[p++] & 127}); continue; }
    if (p + 2 > end) break;
    out.put(tick, kind == 9 && b[p + 1] ? 2 : kind == 8 || kind == 9 ? 0 : 1, {c, b[p] & 127, b[p + 1] & 127});
    notes += kind == 9 && b[p + 1], p += 2;
  }
  return notes < 8 ? Bytes() : out.file(perBeat);
}

Bytes accessSong(Bytes b) { return b.size() > 4 && std::memcmp(b.data(), "BEmd", 4) == 0 ? bemdMidi(b) : b; }

std::vector<Packed> packedIn(const std::string& kind, const Bytes& b) {
  std::vector<Packed> list;
  const size_t size = b.size();
  if (size < 32) return list;
  if (kind == "mdi" && begins(b, "GOLDENAXE\f")) return {{10, size - 10, 0, 6}};
  if (kind == "hmi" && begins(b, "HMIMIDIR")) return {{0, size, 0, 5}};
  if ((kind == "mus" || kind == "sng") && begins(b, "SND:") && b[8] == 2 && le32(&b[4]) + 8 <= size) return {{13, size - 13, le32(&b[9]), 1}};
  if (begins(b, "TPWM") && le32(&b[4]) >= 32 && le32(&b[4]) < (4 << 20) && std::memcmp(&b[9], "MThd", 4) == 0) return {{8, size - 8, le32(&b[4]), 7}};
  if (begins(b, "\xB4\x4C\xCD\x21\x9D\x89" "dlz")) return {{17, size - 17, size_t(b[14] >> 2) << 16 | size_t(le16(&b[15])), 8}};
  if (kind == "hqr") {
    const uint32_t first = le32(b.data());
    if (first < 8 || first % 4 || first >= size) return list;
    for (uint32_t i = 0; i + 4 < first; i += 4) {
      const uint32_t at = le32(&b[i]);
      if (at < first || size_t(at) + 24 > size) continue;
      const uint32_t want = le32(&b[at]), have = le32(&b[at + 4]);
      const int way = le16(&b[at + 8]);
      if (way > 2 || size_t(at) + 10 + have > size || want > (8 << 20)) return {};
      const char* begin = reinterpret_cast<const char*>(&b[at + (way ? 11 : 10)]);
      if ((way && (b[at + 10] & 15) != 15) || (std::memcmp(begin, "FORM", 4) != 0 && std::memcmp(begin, "Creative", 8) != 0)) continue;
      list.push_back({at + 10, have, want, way ? 8 + way : 0});
    }
    return list;
  }
  if (kind == "res" && le32(b.data()) == 16) {
    const uint32_t end = le32(&b[4]);
    if (end <= 24 || end > size) return list;
    for (size_t at = 16; at + 24 < end;) {
      const uint32_t have = le32(&b[at]), want = le32(&b[at + 4]);
      if (have < 5 || at + 4 + have > end) break;
      if (b[at + 8] == 0xFF && std::memcmp(&b[at + 9], "FORM", 4) == 0 && want < (1 << 20) && std::memcmp(&b[at + 18], "SMUS", 4) == 0) list.push_back({at + 8, have - 4, want, 11});
      at += 4 + have;
    }
    return list;
  }
  if (kind == "snd" && b[0] == 1 && !rageMidi(b.data(), size).empty()) return {{0, size, 0, 12}};
  if (kind == "001" && size < (64 << 20)) {
    // (Star Trek's archive: its songs for the first card lie together, those for the others far behind.)
    static const uint8_t with[] = {0xFF, 'F', 'O', 'R', 'M', 0, 0, 0, 0x0E, 0xFF, 'X', 'D', 'I', 'R'};
    size_t last = 0;
    for (auto at = std::search(b.begin(), b.end(), std::begin(with), std::end(with)); at != b.end(); at = std::search(at + 4, b.end(), std::begin(with), std::end(with))) {
      const size_t place = size_t(at - b.begin());
      if (place < 4 || (last && place > last + 65536)) break;
      const size_t want = size_t(le16(&b[place - 4])), have = size_t(le16(&b[place - 2]));
      if (place + have > size) break;
      list.push_back({place, have, want, 3});
      last = place + have;
    }
    return list;
  }
  if (kind == "mid" && le32(b.data()) == size) {
    // (Wing Commander: a list of places, the first behind the list; the top bit says that they are packed.)
    const uint32_t first = le32(&b[4]) & 0xFFFFFF;
    if (first < 8 || first % 4 || first >= size || first > 4096) return list;
    for (uint32_t i = 4; i < first; i += 4) {
      const uint32_t at = le32(&b[i]) & 0xFFFFFF, to = i + 4 < first ? le32(&b[i + 4]) & 0xFFFFFF : uint32_t(size);
      if (at + 8 > size || to > size || to < at) return {};
      if (to - at > 8) list.push_back({at + 4, to - at - 4, le32(&b[at]), b[i + 3] ? 2 : 0});
    }
    return list;
  }
  if (kind == "opl" && size > 40 && b[2] == 0xFF && std::memcmp(&b[3], "FORM", 4) == 0) return {{2, size - 2, 0, 3}};
  if (kind == "war" && le32(b.data()) >= 0x14 && le32(b.data()) <= 0x1A) {
    const size_t count = size_t(le16(&b[4]));
    size_t songs = 0;
    if (8 + count * 4 > size) return list;
    for (size_t i = 0; i < count; ++i) {
      const uint32_t at = le32(&b[8 + i * 4]);
      if (at == 0xFFFFFFFF || at < 8 + count * 4 || size_t(at) + 24 > size) continue;
      const uint32_t head = le32(&b[at]), want = head & 0xFFFFFF;
      const uint8_t* p = &b[at + 4];
      const bool packed = head >> 24 == 0x20;
      const char* begin = reinterpret_cast<const char*>(packed ? p + 1 : p);  // (its first bytes stand as they are)
      if ((packed && (p[0] & 15) != 15) || (std::memcmp(begin, "FORM", 4) != 0 && std::memcmp(begin, "Creative", 8) != 0 && std::memcmp(begin, "RIFF", 4) != 0)) continue;
      list.push_back({at + 4, size - at - 4, want, packed ? 4 : 0});
      if (*begin == 'F') songs = list.size();
    }
    // (Warcraft has its fifteen songs three times: for General MIDI, for the first card, and for the ones with more voices.)
    if (songs == 45) list.erase(list.begin(), list.begin() + 30);
  }
  return list;
}

// Songs packed with PKWARE's library, anywhere in a file: told by what the first letters of a song become.
std::vector<Packed> implodedIn(const Bytes& b) {
  static const uint8_t signs[][4] = {{0x8C, 0x3C, 0x91, 0xD2}, {0x9A, 0x50, 0x41, 0x43}, {0x86, 0x50, 0x69, 0x62}, {0x90, 0x34, 0x49, 0xD2}};  // FORM, MThd, CTMF, HMIM
  std::vector<Packed> list;
  for (size_t i = 0; i + 32 < b.size() && list.size() < 1000; ++i) {
    if (b[i] || b[i + 1] < 4 || b[i + 1] > 6) continue;
    for (const auto& s : signs) if (std::memcmp(&b[i + 2], s, 4) == 0) { list.push_back({i, b.size() - i, 0, 13}); break; }
  }
  return list;
}

std::vector<Packed> piecesOf(const std::string& path, const Bytes& b) {
  if (hasSuffix(path, ".ap") && b.size() > 32) {
    std::vector<Packed> list;
    for (size_t i = 0; i + 32 < b.size(); ++i)
      if (std::memcmp(&b[i], "DBE\1", 4) == 0 && le32(&b[i + 4]) >= 64 && le32(&b[i + 4]) < (1 << 20)) list.push_back({i + 16, b.size() - i - 16, size_t(le32(&b[i + 4])), 14}), i += 15;
    // (Not its pictures and speech, packed in the same way.)
    std::erase_if(list, [&](const Packed& p) { const Bytes head = unLzw(&b[p.at], std::min<size_t>(p.size, 64), 8, 258); return head.size() < 4 || (std::memcmp(head.data(), "FORM", 4) != 0 && std::memcmp(head.data(), "BEmd", 4) != 0); });
    return list;
  }
  if (hasSuffix(path, ".lib") && b.size() > 64 && std::memcmp(b.data(), "LIB\x1A", 4) == 0) {
    std::vector<Packed> list;
    const size_t count = size_t(le16(&b[4]));
    for (size_t i = 0; i < count && 6 + (i + 1) * 17 <= b.size(); ++i) {
      const size_t from = le32(&b[6 + i * 17 + 13]), to = i + 1 < count && 6 + (i + 2) * 17 <= b.size() ? le32(&b[6 + (i + 1) * 17 + 13]) : b.size();
      if (to <= b.size() && from + 32 < to && std::memcmp(&b[from], "            ", 12) == 0) list.push_back({from, to - from, 0, 15});
    }
    return list;
  }
  if (hasSuffix(path, ".lzc") && b.size() > 64 && le32(b.data()) == b.size()) {  // (Origin's: places with a mark in the upper byte)
    std::vector<Packed> list;
    const size_t first = le32(&b[4]) & 0xFFFFFF;
    for (size_t t = 4; t + 4 <= first && t + 4 <= b.size(); t += 4) {
      const size_t from = le32(&b[t]) & 0xFFFFFF, to = t + 8 <= first ? le32(&b[t + 4]) & 0xFFFFFF : b.size();
      if (from + 16 < b.size() && to > from && to <= b.size() && le32(&b[from]) < (1 << 20)) list.push_back({from + 4, to - from - 4, size_t(le32(&b[from])), 2});
    }
    return list;
  }
  auto list = packedIn(extensionOf(path), b);
  return list.empty() ? implodedIn(b) : list;
}

Bytes unpack(const Bytes& b, const Packed& p) {
  const uint8_t* from = b.data() + p.at;
  switch (p.way) {
    case 0: return Bytes(from, from + std::min(p.want ? p.want : p.size, p.size));
    case 1: return unLzw(from, p.size, p.want, 257);
    case 2: return unLzw(from, p.size, p.want, 258);
    case 3: return unRuns(from, p.size);
    case 4: return unRing(from, p.size, p.want);
    case 5: return newerHmi(from, p.size);
    case 7: return unTpwm(from, p.size, p.want);
    case 14: return accessSong(unLzw(from, p.size, p.want, 258));
    case 15: return holmesMidi(from, p.size);
    case 13: return unImplode(from, p.size, 4 << 20);
    case 8: return unDiet(from, p.size, p.want);
    case 9: case 10: return unWords(from, p.size, p.want, 4, p.way - 7, 1);
    case 11: return smusMidi(unWords(from, p.size, p.want, 6, 3, 0));
    case 12: return rageMidi(from, p.size);
    case 6: return unRepeat(unLzw(from, p.size, 0, 257));
  }
  return {};
}

// --- Origin's songs ------------------------------------------------------------------------------------------------------------

// Commands by their upper half, the channel in the lower one; 60 steps a second.
std::shared_ptr<NoteSong> originSong(const Bytes& packed) {
  if (packed.size() < 12 || packed[2] || packed[3]) return nullptr;
  const size_t want = le32(packed.data());
  if (want < 24 || want + 4 <= packed.size() || want > 65535 || packed[4] != 0 || !(packed[5] & 1)) return nullptr;  // (it begins with the packer's 256)
  const Bytes b = unLzw(packed.data() + 4, packed.size() - 4, want, 258);
  if (b.empty()) return nullptr;
  static constexpr int kPitch[24] = {0, 0x158, 0x182, 0x1B0, 0x1CC, 0x203, 0x241, 0x286, 0, 0x16A, 0x196, 0x1C7, 0x1E4, 0x21E, 0x25F, 0x2A8, 0, 0x147, 0x16E, 0x19A, 0x1B5, 0x1E9, 0x224, 0x266};
  DosWrites out("ORIGIN");
  struct Voice { int pitch = 0, slide = 0, wave = 0, depth = 0, much = 0, quiet = 0, fade = 0, wait = 0, each = 0; bool down = false; } voices[9];
  struct Call { int times; size_t from, back; };
  std::vector<Call> calls;
  size_t places[9] = {}, pos = 0, loop = 0;
  double loopAt = 0;
  bool bad = false;
  int64_t step = 0;
  const auto byte = [&]() -> int { if (pos >= b.size()) { bad = true; return 0; } return b[pos++]; };
  const auto tune = [&](int c, int pitch) { out.put(0xA0 + c, pitch & 255), out.put(0xB0 + c, pitch >> 8 & 255); };
  const auto packedPitch = [](int v) { return kPitch[(v & 31) < 24 ? v & 31 : 0] + (v >> 5 << 10); };
  out.put(1, 32);
  while (!bad && step < 60 * 1200) {
    int wait = -1;
    for (int commands = 0; wait < 0 && !bad; ++commands) {
      if (commands > 20000) return nullptr;
      const int command = byte(), c = command & 15;
      if (bad) break;
      Voice none, &v = c < 9 ? voices[c] : none;
      const auto play = [&](bool strike) {
        const int pitch = packedPitch(byte());
        if (c > 8) return;
        if (strike) v.down = false, v.wave = 0, tune(c, pitch);
        v.pitch = pitch | (strike ? 0x2000 : 0);
        tune(c, v.pitch);
      };
      switch (command >> 4) {
        case 0: play(false); break;
        case 1: play(true); break;
        case 2: {  // (the pitch alone, the key as it was struck)
          const int pitch = packedPitch(byte()) | 0x2000;
          if (c < 9) v.pitch = pitch, tune(c, pitch);
          break;
        }
        case 3: {
          const int quiet = byte();
          v.fade = 0;
          if (c < 9) out.put(0x43 + kDosOperator[c], v.quiet = quiet);
          break;
        }
        case 4: { const int quiet = byte(); if (c < 9) out.put(0x40 + kDosOperator[c], quiet); break; }
        case 5: v.slide = int8_t(byte()); break;
        case 6: { const int x = byte(); v.depth = x >> 4, v.much = x & 15; break; }
        case 7: {
          const int i = byte();
          if (c > 8 || i > 8 || !places[i]) break;
          const uint8_t* s = &b[places[i]];
          for (int side = 0; side < 2; ++side, s += 5)
            for (int k = 0; k < 5; ++k) out.put(std::array<int, 5>{0x20, 0x40, 0x60, 0x80, 0xE0}[size_t(k)] + side * 3 + kDosOperator[c], s[k]);
          out.put(0xC0 + c, *s);
          break;
        }
        case 8:
          if (c == 1) {
            Call call{byte(), 0, 0};
            call.from = size_t(byte());
            call.from |= size_t(byte()) << 8, call.back = pos, pos = call.from;
            if (calls.size() > 32) return nullptr;
            calls.push_back(call);
          } else if (c == 2) {
            wait = byte();
          } else if (c == 3) {
            const int i = byte();
            if (i > 8 || pos + 11 > b.size()) return nullptr;
            places[i] = pos, pos += 11;
          } else if (c == 5 || c == 6) {
            const int x = byte();
            if (x >> 4 < 9) voices[x >> 4].fade = c == 5 ? 1 : -1, voices[x >> 4].wait = voices[x >> 4].each = (x & 15) + 1;
          } else {
            return nullptr;
          }
          break;
        case 14: loop = pos, loopAt = double(step); break;
        case 15:
          if (!calls.empty()) {
            if (--calls.back().times == 0) pos = calls.back().back, calls.pop_back();
            else pos = calls.back().from;
          } else {
            const double each = OplSong::kRate / 60.0;
            out.song->length = std::llround(double(step) * each);
            if (double(step) - loopAt > 600) out.song->loopStart = std::llround(loopAt * each), out.song->loopEnd = out.song->length;
            return out.song->notes >= 4 && step > 30 ? out.song : nullptr;
          }
          break;
        default: return nullptr;
      }
    }
    // (A wait of nothing is a step all the same.)
    for (int left = std::max(wait, 1); left > 0; --left) {
      out.time(double(step) * OplSong::kRate / 60);
      for (int c = 0; c < 9; ++c) {
        Voice& v = voices[c];
        if (v.slide) tune(c, v.pitch = (v.pitch + v.slide) & 0xFFFF);
        else if (v.much && v.pitch & 0x2000) {
          if (v.wave >= v.depth) v.down = true;
          else if (v.wave <= 0) v.down = false;
          v.wave += v.down ? -1 : 1;
          tune(c, (v.pitch + (v.wave - (v.depth >> 1)) * v.much) & 0xFFFF);
        }
        if (v.fade && --v.wait == 0) {
          v.wait = v.each;
          const int quiet = v.quiet + v.fade;
          if (quiet > 63 || quiet < 0) v.fade = 0;
          out.put(0x43 + kDosOperator[c], v.quiet = std::clamp(quiet, 0, 63));
        }
      }
      ++step;
      out.time(double(step) * OplSong::kRate / 60);
    }
  }
  return nullptr;
}

// --- The Loudness system ---------------------------------------------------------------------------------------------------------

// A count, places, then the songs one behind the other. A song: its speed, instruments of 46 bytes, the order (a place and
// a transposition for each of nine channels), and patterns of 16-bit words.
std::vector<std::pair<size_t, size_t>> loudParts(const Bytes& b) {
  std::vector<std::pair<size_t, size_t>> list;
  if (b.size() < 200) return list;
  const size_t count = size_t(le16(b.data()));
  if (count < 2 || count > 200 || le32(&b[2]) != 2 + count * 4) return list;
  for (size_t i = 0; i < count; ++i) {
    const size_t at = le32(&b[2 + i * 4]), to = i + 1 < count ? le32(&b[6 + i * 4]) : b.size();
    if (at >= to || to > b.size()) return {};
    list.push_back({at, to - at});
  }
  return list;
}

class Loud {
public:
  explicit Loud(const uint8_t* b, size_t size) : b_(b), size_(size) {}

  std::shared_ptr<NoteSong> song() {
    if (size_ < 100 || b_[0] > 2) return nullptr;
    const int speed = le16(b_ + 1);
    tempo_ = b_[3];
    const int rows = b_[4];
    sounds_ = le16(b_ + 15);
    const size_t order = 17 + size_t(sounds_) * 46;
    if (speed < 200 || rows == 0 || sounds_ == 0 || sounds_ > 63 || order + 4 > size_) return nullptr;
    const int places = le16(b_ + order);
    const size_t patterns = order + 2 + size_t(places) * 27 + 2;
    if (places == 0 || places > 255 || patterns >= size_) return nullptr;
    const size_t words = (size_ - patterns) / 2;
    out_.put(1, 0x20), out_.put(8, 0), set(0xBD, b_[14]);
    for (int c = 0; c < 9; ++c) {
      const int op = kDosOperator[c];
      for (const int side : {0, 3}) out_.put(0x40 + op + side, 0x3F), out_.put(0x60 + op + side, 0xFF), out_.put(0x80 + op + side, 0xFF);
    }
    const double each = OplSong::kRate * double(speed) / 1193182.0;
    std::map<int, double> seen;
    double at = 0;
    int place = 0, row = 0, wait = 3;
    bool playing = true;
    for (int64_t steps = 0; playing && steps < 400000; ++steps) {
      out_.time(at);
      fading();
      for (int c = 0; c < 9; ++c) if (voices_[c].later && --voices_[c].later == 0) strike(voices_[c].laterSound, c, voices_[c].laterTune);
      if (!wait) {
        if (row == 0) {
          if (place >= places) place = 0;
          const auto was = seen.find(place);
          if (was != seen.end()) {
            finish(at, was->second);
            break;
          }
          seen[place] = at;
        }
        int jump = -1;
        for (int c = 0; c < 9; ++c) {
          Voice& v = voices_[c];
          if (v.rest) { --v.rest; continue; }
          const uint8_t* cell = b_ + order + 2 + (size_t(place) * 9 + size_t(c)) * 3;
          const size_t word = size_t(le16(cell)) / 2 + size_t(v.read);
          ++v.read;
          const int value = word < words ? le16(b_ + patterns + word * 2) : 0x8001;
          if (!value) continue;
          command(c, v, value, cell[2], place, jump, playing);
        }
        wait = tempo_;
        if (jump >= 0 || ++row >= rows) {
          row = 0;
          for (Voice& v : voices_) v.read = v.rest = 0;
          place = jump >= 0 ? jump : place + 1;
        }
      } else {
        --wait;
      }
      for (int c = 0; c < 9; ++c) shape(c);
      at += each;
      if (at > OplSong::kRate * 1500.0) return nullptr;
    }
    if (!out_.song->length) finish(at, -1);
    return out_.song->notes >= 4 ? out_.song : nullptr;
  }

private:
  struct Voice {
    int target = 0, tune = 0, read = 0, rest = 0, fine = 0, glideTo = 0, glide = 0, volume = 0, modulator = 0, carrier = 0;
    int vibWait = 0, vibSpeed = 0, vibDepth = 0, vibAt = 0, keep = 0, key = 0;
    struct Wave { int wait = 0, speed = 0, depth = 0, at = 0; } shakes[2];  // the modulator's loudness, the carrier's
    int arpSize = 0, arpSpeed = 0, arpAt = 0, arpCount = 0, arp[12] = {};
    int later = 0, laterSound = 0, laterTune = 0;
  };
  const uint8_t* b_;
  size_t size_;
  DosWrites out_{"LDS"};
  Voice voices_[9];
  int chip_[256] = {};
  int tempo_ = 0, sounds_ = 0, loud_ = 0, main_ = 0, fade_ = 0;

  void set(int reg, int value) { if (chip_[reg] != (value & 255)) out_.put(reg, chip_[reg] = value & 255); }
  void set(int reg, int keep, int value) { set(reg, (chip_[reg] & keep) | value); }
  void finish(double at, double back) {
    out_.song->length = std::llround(at);
    if (back >= 0 && at - back > 2 * OplSong::kRate) out_.song->loopStart = std::llround(back), out_.song->loopEnd = out_.song->length;
  }
  // 192 steps to the octave.
  static int pitch(int tune) {
    const int n = tune & 0xFFFF;
    const double f = 343.0 * std::pow(2.0, double(n % 192) / 192.0);
    return int(f + 0.35) | ((n / 192 - 1) & 7) << 10;
  }
  static int bent(int tune, int arp) { return arp >= 0x800 ? tune - (arp ^ 0xFF0) - 16 : tune + arp; }
  void sound(int c, int tune) {
    const int p = pitch(tune);
    set(0xA0 + c, p & 255), set(0xB0 + c, 0x20, (p >> 8) & 0x1F);
  }

  void fading() {
    if (!fade_) return;
    if (fade_ <= 128) {
      if (loud_ > fade_ || loud_ == 0) loud_ = (loud_ - fade_) & 255;
      else loud_ = 1, fade_ = 0;
    } else if (((loud_ + 256 - fade_) & 255) <= main_) {
      loud_ = (loud_ + 256 - fade_) & 255;
    } else {
      loud_ = main_, fade_ = 0;
    }
  }

  void command(int c, Voice& v, int value, int shift, int place, int& jump, bool& playing) {
    const int high = value >> 8, low = value & 255;
    if (high < 0x80) {
      const int by = (shift & 127) - (shift & 64 ? 128 : 0);
      const int which = (shift & 128 ? low + by : low) & 63, tune = (shift & 128 ? high : high + by) * 16;
      if (const int wait = b_[5 + c]) v.later = wait, v.laterSound = which, v.laterTune = tune;
      else strike(which, c, tune);
      return;
    }
    switch (high) {
      case 0x80: v.rest = low; break;
      case 0xFF:
        v.carrier = ((v.carrier & 63) * low >> 6) & 63;
        if (chip_[0xC0 + c] & 1) v.modulator = ((v.modulator & 63) * low >> 6) & 63;
        break;
      case 0xFE: tempo_ = low & 63; break;
      case 0xFD: v.volume = low; break;
      case 0xFC: playing = false; break;
      case 0xFB: v.key = 1; break;
      case 0xFA: jump = place + 1; break;
      case 0xF9: jump = low; break;
      case 0xF8: v.tune = 0; break;
      case 0xF7: v.vibWait = 0, v.vibSpeed = (low >> 4) + 2, v.vibDepth = (low & 15) + 1; break;
      case 0xF6: v.glideTo = low; break;
      case 0xF5: v.fine = low; break;
      case 0xF4: loud_ = main_ = low, fade_ = 0; break;
      case 0xF3: fade_ = low; break;
      case 0xF2: v.keep = low; break;
      default: if (high < 0xA0) v.glideTo = high & 31; break;
    }
  }

  int level(int volume, bool whole) const { return (volume & 0xC0) | (whole && loud_ ? (volume & 63) * loud_ >> 8 : volume & 63); }

  void strike(int which, int c, int tune) {
    if (which >= sounds_) return;
    const uint8_t* s = b_ + 17 + size_t(which) * 46;
    Voice& v = voices_[c];
    const int op = kDosOperator[c];
    const auto near = [](int x) { return ((x + 0x80) & 255) - 0x80; };
    tune += near(s[14] + v.fine);
    if (!s[20]) tune = s[21] * 16 > 0x800 ? tune - ((s[21] * 16) ^ 0xFF0) - 16 : tune + s[21] * 16;
    if (v.glideTo) {
      v.target = tune, v.glide = v.glideTo, v.glideTo = v.fine = 0;
      return;
    }
    const auto scaled = [&](int volume) { return (volume & 0xC0) | ((volume & 63) * v.volume >> 6); };
    v.modulator = v.volume && s[10] & 1 ? scaled(s[1]) : s[1];
    v.carrier = v.volume ? scaled(s[6]) : s[6];
    set(0x20 + op, s[0]), set(0x40 + op, level(v.modulator, s[10] & 1) ^ 63);
    set(0x60 + op, s[2]), set(0x80 + op, s[3]), set(0xE0 + op, s[4]);
    set(0x23 + op, s[5]), set(0x43 + op, level(v.carrier, true) ^ 63);
    set(0x63 + op, s[7]), set(0x83 + op, s[8]), set(0xE3 + op, s[9]);
    set(0xC0 + c, s[10]);
    set(0xB0 + c, 0xDF, 0);
    const int p = pitch(tune);
    if (!s[13] && s[12] && v.tune) {
      v.target = tune, v.glide = s[12];
      set(0xB0 + c, 0xDF, 0x20);
    } else {
      set(0xA0 + c, p & 255), set(0xB0 + c, 0x20 | p >> 8);
      v.tune = tune, v.target = s[13] ? tune + near(s[13]) : tune;
      if (s[13]) v.glide = s[12];
    }
    v.vibWait = s[15] ? s[16] : 0, v.vibSpeed = s[15] ? (s[15] >> 4) + 2 : 0, v.vibDepth = s[15] ? (s[15] & 15) + 1 : 0;
    if (!(v.keep & 0xF0)) v.shakes[0] = {(s[19] & 0xF0) >> 3, s[17] >> 4, s[17] & 15, 0};
    if (!(v.keep & 0x0F)) v.shakes[1] = {(s[19] & 15) << 1, s[18] >> 4, s[18] & 15, 0};
    v.arpSize = s[20] & 15, v.arpSpeed = s[20] >> 4;
    for (int i = 0; i < 12; ++i) v.arp[i] = s[21 + i];
    v.key = s[11];
    v.volume = v.glideTo = v.fine = v.vibAt = v.arpAt = v.arpCount = 0;
  }

  // What goes on between the rows.
  void shape(int c) {
    Voice& v = voices_[c];
    if (v.key > 0) {
      if (v.key == 1) set(0xB0 + c, 0xDF, 0);
      --v.key;
    }
    int arp = 0;
    if (v.arpSize) {
      arp = v.arp[std::min(v.arpAt, 11)] * 16;
      if (arp == 0x800) {
        if (v.arpAt > 0) v.arp[0] = v.arp[v.arpAt - 1];
        v.arpSize = 1, v.arpAt = 0, arp = v.arp[0] * 16;
      }
      if (v.arpCount == v.arpSpeed) v.arpAt = v.arpAt + 1 >= v.arpSize ? 0 : v.arpAt + 1, v.arpCount = 0;
      else ++v.arpCount;
    }
    if (v.tune && v.tune != v.target) {
      v.tune = v.tune > v.target ? std::max(v.target, v.tune - v.glide) : std::min(v.target, v.tune + v.glide);
      sound(c, bent(v.tune, arp));
    } else if (!v.vibWait && v.vibDepth) {
      static const auto wave = [] { std::array<int, 64> w{}; for (int i = 0; i < 64; ++i) w[size_t(i)] = int(255 * std::sin(i * 3.14159265358979 / 64) + 0.5); return w; }();
      const int by = wave[size_t(v.vibAt & 63)] * v.vibDepth >> 8;
      sound(c, bent(v.vibAt & 64 ? v.tune - by : v.tune + by, arp));
      v.vibAt = (v.vibAt + v.vibSpeed) & 255;
    } else {
      if (v.vibWait) --v.vibWait;
      if (v.arpSize) sound(c, bent(v.tune, arp));
    }
    for (int side = 0; side < 2; ++side) {
      Voice::Wave& w = v.shakes[side];
      const int volume = (side ? v.carrier : v.modulator) & 63, reg = 0x40 + side * 3 + kDosOperator[c];
      const bool whole = side || chip_[0xC0 + c] & 1;
      int now = volume;
      if (w.wait) {
        --w.wait;
        if (!loud_ || !whole) continue;
      } else if (w.depth) {
        static const auto wave = [] { std::array<int, 128> t{}; for (int i = 0; i < 128; ++i) { const double s = std::sin(i * 3.14159265358979 / 128); t[size_t(i)] = int(255 * s * s + 0.5); } return t; }();
        now = std::max(0, volume - (wave[size_t(w.at & 127)] * w.depth >> 8));
        w.at = (w.at + w.speed) & 255;
      }
      set(reg, 0xC0, level(now, whole) ^ 63);
    }
  }
};

} // namespace

size_t dosPieces(const std::string& path, const std::vector<uint8_t>& bytes) { return piecesOf(path, bytes).size(); }

bool dosLoose(const std::string& path, const std::vector<uint8_t>& bytes) {
  const auto list = piecesOf(path, bytes);
  return !list.empty() && list[0].way == 13;
}

std::vector<uint8_t> dosPiece(const std::string& path, const std::vector<uint8_t>& bytes, size_t which) {
  const auto list = piecesOf(path, bytes);
  return which < list.size() ? unpack(bytes, list[which]) : Bytes();
}

size_t dosChipParts(const std::string& kind, const std::vector<uint8_t>& bytes) {
  if (kind == "m") return bytes.size() > 12 && bytes.size() < 65536 ? 1 : 0;
  return kind == "mus" ? loudParts(bytes).size() : 0;
}

std::shared_ptr<NoteSong> dosChipSong(const std::string& kind, const std::vector<uint8_t>& bytes, size_t which) {
  if (kind == "m") return which ? nullptr : originSong(bytes);
  const auto list = loudParts(bytes);
  return which < list.size() ? Loud(bytes.data() + list[which].first, list[which].second).song() : nullptr;
}

} // namespace gamemusic
