// The driver works in steps of a hundredth of a second: first the songs' tracks (48 ticks to a beat), then every voice's envelope and swings, then its pitch,
// loudness and side go to the sound hardware. Written from what the driver in Pokemon Mystery Dungeon - Explorers of Sky does.
#include "dse.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <set>

namespace gamemusic {
namespace {

int at16(const uint8_t* p) { return p[0] | p[1] << 8; }
int signed16(const uint8_t* p) { return int16_t(at16(p)); }
uint32_t at32(const uint8_t* p) { return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24; }

constexpr int kStep = 441;            // values of sound in a step
constexpr int64_t kStepTime = 10000;  // in millionths of a second
constexpr int kTicks = 48;

constexpr int kSteps[89] = {7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97, 107, 118, 130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796, 876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767};
constexpr int kNext[8] = {-1, -1, -1, -1, 2, 4, 6, 8};
constexpr int kPauses[16] = {96, 72, 64, 48, 36, 32, 24, 18, 16, 12, 9, 8, 6, 4, 3, 2};

// How long an envelope's part lasts, in thousandths of a second: multiplied with the envelope's own number, or as it stands (0).
constexpr int kTimes[128] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31, 32, 35, 40, 45, 51, 57, 64, 72, 80, 88, 98, 109, 120, 131, 144, 158, 172, 188, 204, 222, 240, 260, 281, 303, 327, 352, 378, 406, 435, 466, 498, 532, 568, 606, 645, 686, 729, 775, 822, 871, 923, 977, 1030, 1090, 1150, 1220, 1280, 1350, 1420, 1570, 1650, 1740, 1820, 1910, 2010, 2100, 2200, 2310, 2410, 2520, 2640, 2750, 2880, 3000, 3130, 3260, 3400, 3550, 3690, 3840, 4000, 4160, 4330, 4500, 4670, 4850, 5040, 5230, 5430, 5630, 5840, 6050, 6270, 6490, 6720, 6960, 7200, 7450, 7710, 7970, 8240, 8520, 8800, 9090, 10000, 32767};
constexpr int kLongTimes[128] = {0, 4, 7, 10, 15, 21, 28, 36, 46, 58, 72, 87, 104, 123, 145, 168, 389, 446, 508, 575, 648, 726, 810, 901, 997, 1100, 1210, 1326, 1449, 1580, 1717, 1862, 3023, 3264, 3517, 3782, 4060, 4351, 4655, 4972, 5302, 5647, 6005, 6378, 6765, 7167, 7584, 8017, 11286, 11904, 12544, 13205, 13889, 14594, 15323, 16074, 16848, 17646, 18468, 19315, 20185, 21081, 22002, 22948, 29900, 31147, 32428, 33742, 35089, 36471, 37887, 39338, 40824, 42346, 43904, 45499, 47130, 48798, 50503, 52247, 64834, 67019, 69250, 71528, 73854, 76228, 78651, 81122, 83643, 86213, 88834, 91506, 94229, 97003, 99829, 102707, 123245, 126727, 130272, 133879, 137551, 141286, 145086, 148951, 152882, 156879, 160942, 165072, 169270, 173536, 177870, 182274, 213424, 218616, 223888, 229241, 234676, 240193, 245793, 251476, 257242, 263093, 269029, 275050, 281157, 287351, 293632, 2147483647};

struct Wave {
  std::vector<float> data;
  int64_t loopStart = 0, loopEnd = 0;  // none when equal
};
struct Swing {  // a slow wave on pitch, loudness or side
  int on = 0, what = 0, shape = 0, depth = 0, period = 0, delay = 0, fade = 0;  // on: 1; 3 as strong as the track says. what: 1 pitch, 2 loudness, 3 side
  void read(const uint8_t* p) { on = p[1], what = p[2], shape = p[3], depth = int32_t(at32(p + 4)), period = at16(p + 8), delay = at16(p + 10), fade = at16(p + 12); }
};
struct Shape {  // an envelope: its first level, then the times of attack, hold, decay (to the level sustain), the slow fade and the release
  int on = 0, times = 0, first = 0, attack = 0, decay = 0, sustain = 0, hold = 0, fade = 0, release = 0;
  void read(const uint8_t* p) { on = p[0], times = p[1], first = p[8], attack = p[9], decay = p[10], sustain = int8_t(p[11]), hold = p[12], fade = p[13], release = p[14]; }
};
struct Split {
  int bendRange = 0, low = 0, high = 127, softest = 0, loudest = 127, wave = 0, tune = 0, transpose = 0, volume = 127, pan = 64, group = 0;
  Shape shape;
};
struct Group { int number = 0, most = -1, rank = 8, from = 0, to = 255; };  // how many of its notes sound at once, and on which voices
struct Program {
  int volume = 127;
  Swing swings[4];
  std::vector<Split> splits;
  std::vector<Group> groups;  // (its own ones: the first version)
};

} // namespace

struct DseBank {
  std::map<int, Program> programs;
  std::vector<Group> groups;
  std::map<int, Wave> waves;
};

std::string dseLabel(const uint8_t* b, size_t size) {
  if (size < 0x30 || (std::memcmp(b, "smdl", 4) != 0 && std::memcmp(b, "swdl", 4) != 0)) return {};
  std::string s;
  for (int i = 0x20; i < 0x2F && b[i] >= 0x20 && b[i] < 0x7F; ++i) s += char(b[i]);
  // (Their endings, whole or cut off: "BGM_BATTLE_01.S")
  if (const size_t dot = s.rfind('.'); dot != std::string::npos && dot > 0 && s.size() - dot <= 4) s.resize(dot);
  return s;
}
int64_t dseSize(const uint8_t* b, bool song) {
  if (std::memcmp(b, song ? "smdl" : "swdl", 4) != 0 || at32(b + 4) || (at16(b + 12) != 0x0415 && at16(b + 12) != 0x0402)) return 0;
  const int64_t size = at32(b + 8);
  return size > 0x60 && size < (32 << 20) ? size : 0;
}

void DseBanks::add(const std::string& path, std::shared_ptr<Source> file, int64_t offset, int64_t size) {
  uint8_t h[0x40];
  if (size < 0x50 || !file || !file->read(offset, h, sizeof h) || !dseSize(h, false)) return;
  places_.push_back({path, std::move(file), offset, at16(h + 14), dseLabel(h, sizeof h)});
}
const DseBanks::Place* DseBanks::find(int number, const std::string& near, const std::string& label) const {
  const Place* best = nullptr;
  int most = -1;
  const std::string folder = near.substr(0, near.rfind('/') + 1), stem = near.substr(0, near.rfind('.'));
  for (const Place& p : places_) {
    if (p.number != number) continue;
    const int score = 4 * (p.path.substr(0, p.path.rfind('.')) == stem) + 2 * (!label.empty() && p.label == label) + (p.path.compare(0, folder.size(), folder) == 0);
    if (score > most) most = score, best = &p;
  }
  return best;
}

namespace {

class Unpacked : public Source {
public:
  explicit Unpacked(std::vector<uint8_t> bytes) : bytes_(std::move(bytes)) {}
  bool read(int64_t offset, void* out, size_t size) override {
    if (offset < 0 || offset > int64_t(bytes_.size()) || size > bytes_.size() - size_t(offset)) return false;
    std::memcpy(out, bytes_.data() + offset, size);
    return true;
  }
  int64_t size() const override { return int64_t(bytes_.size()); }

private:
  std::vector<uint8_t> bytes_;
};
// Nintendo's way of squeezing: a byte says which of the next eight are copies of what came before.
std::vector<uint8_t> unsqueeze(const uint8_t* s, size_t size, size_t whole) {
  std::vector<uint8_t> out;
  if (whole > (4 << 20)) return out;
  out.reserve(whole);
  for (size_t i = 0; out.size() < whole && i < size;) {
    const int flags = s[i++];
    for (int k = 0x80; k && out.size() < whole; k >>= 1) {
      if (!(flags & k)) { if (i >= size) return {}; out.push_back(s[i++]); continue; }
      if (i + 1 >= size) return {};
      const size_t n = size_t(s[i] >> 4) + 3, back = (size_t(s[i] & 15) << 8 | s[i + 1]) + 1;
      i += 2;
      if (back > out.size()) return {};
      for (size_t j = 0; j < n && out.size() < whole; ++j) out.push_back(out[out.size() - back]);
    }
  }
  return out;
}
// What lies in a packed file, looking every so many bytes.
void lookThrough(const std::shared_ptr<Source>& file, int64_t size, int every, std::vector<DsePlace>& out) {
  std::vector<uint8_t> part;
  constexpr int64_t kPart = 1 << 20;
  for (int64_t at = 0; at + 0x40 <= size;) {
    part.resize(size_t(std::min(kPart, size - at)));
    if (!file->read(at, part.data(), part.size())) return;
    int64_t next = at + (int64_t(part.size()) - 0x40) / every * every + every;
    for (size_t i = 0; i + 0x40 <= part.size(); i += size_t(every)) {
      if (part[i] != 's' || part[i + 2] != 'd' || part[i + 3] != 'l') continue;
      const int64_t song = dseSize(part.data() + i, true), bank = song ? 0 : dseSize(part.data() + i, false), n = song + bank;
      if (!n || at + int64_t(i) + n > size) continue;
      out.push_back({file, at + int64_t(i), n, song > 0});
      next = at + int64_t(i) + (n + every - 1) / every * every;
      break;
    }
    at = next;
  }
}

} // namespace

std::vector<DsePlace> dsePlaces(std::shared_ptr<Source> file, int64_t size) {
  std::vector<DsePlace> out;
  uint8_t h[0x50];
  if (!file || size < int64_t(sizeof h) || !file->read(0, h, sizeof h)) return out;
  if (std::memcmp(h, "smdl", 4) == 0 || std::memcmp(h, "swdl", 4) == 0) {
    const bool song = h[1] == 'm';
    if (const int64_t n = dseSize(h, song); n && n <= size) out.push_back({std::move(file), 0, n, song});
  } else if ((std::memcmp(h, "SIR0", 4) == 0 && (std::memcmp(h + 0x40, "swdl", 4) == 0 || std::memcmp(h + 0x40, "smdl", 4) == 0)) || (std::memcmp(h, "MAIN", 4) == 0 && std::memcmp(h + 16, "JTBL", 4) == 0)) {
    lookThrough(file, size, 16, out);
  } else if (h[0] == 0x10 && std::memcmp(h + 5, "LPC2", 4) == 0 && size < (4 << 20)) {
    std::vector<uint8_t> b(static_cast<size_t>(size));
    if (!file->read(0, b.data(), b.size())) return out;
    if (auto all = unsqueeze(b.data() + 4, b.size() - 4, at32(h) >> 8); all.size() > 0x60) {
      const int64_t n = int64_t(all.size());
      lookThrough(std::make_shared<Unpacked>(std::move(all)), n, 4, out);
    }
  } else if (std::memcmp(h, "GFSA", 4) == 0 && size < (256 << 20)) {
    // (Their lists of names are squeezed too; the little archives in it are known by how they begin.)
    std::vector<uint8_t> part;
    constexpr int64_t kPart = 4 << 20, kMost = 1 << 20;
    for (int64_t at = 0; at + 16 < size; at += kPart) {
      part.resize(size_t(std::min(kPart + kMost, size - at)));
      if (!file->read(at, part.data(), part.size())) break;
      for (size_t i = 0; i + 16 < part.size() && i < size_t(kPart); i += 4) {
        const uint8_t* p = part.data() + i;
        if ((p[0] & 7) != 1 || p[3] || p[4] || std::memcmp(p + 5, "GFSP", 4) != 0) continue;
        if (auto all = unsqueeze(p + 4, std::min(part.size() - i - 4, size_t(kMost)), at32(p) >> 3); all.size() > 0x60) {
          const int64_t n = int64_t(all.size());
          lookThrough(std::make_shared<Unpacked>(std::move(all)), n, 4, out);
        }
      }
    }
  }
  return out;
}

namespace {

// The parts of such a file: "wavi", "prgi", "kgrp", "pcmd", "trk "...
struct Part { const uint8_t* data; size_t size; int64_t offset; };
std::multimap<std::string, Part> partsOf(const std::vector<uint8_t>& b, size_t from) {
  std::multimap<std::string, Part> out;
  for (size_t p = from; p + 16 <= b.size();) {
    const std::string name(reinterpret_cast<const char*>(b.data() + p), 4);
    const size_t size = at32(b.data() + p + 12);
    if (name == "eod " || name == "eoc ") break;
    out.emplace(name, Part{b.data() + p + 16, std::min(size, b.size() - p - 16), int64_t(p + 16)});
    if (size > b.size()) break;
    p += 16 + size, p += (16 - p % 16) % 16;
  }
  return out;
}

Wave readWave(const uint8_t* info, Source& image, int64_t sound, bool old) {
  Wave w;
  const int kind = at16(info + (old ? 0x08 : 0x12)) >> 8;
  const uint8_t* place = info + (old ? 0x14 : 0x24);
  const int64_t loop = int64_t(at32(place + 4)) * 4, rest = int64_t(at32(place + 8)) * 4, bytes = loop + rest;
  if (bytes <= 0 || bytes > (16 << 20)) return w;
  std::vector<uint8_t> raw;
  raw.resize(size_t(bytes));
  if (!image.read(sound + at32(place), raw.data(), raw.size())) return w;
  int64_t from = 0;
  if (kind == 0) {
    for (const uint8_t v : raw) w.data.push_back(float(int8_t(v)) / 128);
    from = loop;
  } else if (kind == 1) {
    for (size_t i = 0; i + 1 < raw.size(); i += 2) w.data.push_back(float(int16_t(at16(raw.data() + i))) / 32768);
    from = loop / 2;
  } else if (kind == 2 && raw.size() > 4) {
    int value = int16_t(at16(raw.data())), step = std::clamp(at16(raw.data() + 2) & 0x7F, 0, 88);
    for (size_t i = 0; i < (raw.size() - 4) * 2; ++i) {
      const int n = raw[4 + i / 2] >> (i & 1 ? 4 : 0) & 15, by = kSteps[step];
      int d = by >> 3;
      if (n & 1) d += by >> 2;
      if (n & 2) d += by >> 1;
      if (n & 4) d += by;
      value = n & 8 ? std::max(value - d, -32767) : std::min(value + d, 32767);
      step = std::clamp(step + kNext[n & 7], 0, 88);
      w.data.push_back(float(value) / 32768);
    }
    from = std::max<int64_t>(loop - 4, 0) * 2;
  }
  if (info[old ? 0x11 : 0x15] && from < int64_t(w.data.size())) w.loopStart = from, w.loopEnd = int64_t(w.data.size());
  return w;
}

// A bank with the programs a song uses, and their samples (its own, or those of the bank it names).
std::shared_ptr<DseBank> readBank(const DseBanks& banks, const DseBanks::Place& place, const std::set<int>& programs, bool sounds) {
  auto head = [&](Source& file, const DseBanks::Place& p, std::vector<uint8_t>& b) {
    uint8_t h[0x50];
    if (!file.read(p.offset, h, sizeof h)) return int64_t(0);
    const int64_t size = dseSize(h, false);
    // (Without the samples' sound, which comes last.)
    const uint32_t sound = at32(h + 0x40);
    b.resize(size_t(sound >> 16 == 0xAAAA || int64_t(sound) >= size ? size : size - sound));
    return file.read(p.offset, b.data(), b.size()) ? size : int64_t(0);
  };
  std::vector<uint8_t> b;
  auto file = place.file;
  if (!head(*file, place, b) || b.size() < 0x50) return nullptr;
  // (The first version, of Luminous Arc, has the same things closer together, and the groups in every program.)
  const bool old = at16(b.data() + 12) == 0x0402;
  const int before = old ? 144 : 32, skip = old ? 2 : 0;
  auto out = std::make_shared<DseBank>();
  const auto parts = partsOf(b, 0x50);
  const auto programsPart = parts.find("prgi"), wavesPart = parts.find("wavi"), groupsPart = parts.find("kgrp");
  if (programsPart == parts.end() || wavesPart == parts.end()) return nullptr;
  if (groupsPart != parts.end()) for (size_t i = 0; i + 8 <= groupsPart->second.size; i += 8) {
    const uint8_t* q = groupsPart->second.data + i;
    out->groups.push_back({at16(q), int8_t(q[2]), q[3], q[4], q[5]});
  }
  if (out->groups.empty()) out->groups.push_back({});
  std::set<int> waves;
  const Part& g = programsPart->second;
  for (const int n : programs) {
    if (n < 0 || n >= (old ? b[0x47] : at16(b.data() + 0x48)) || size_t(n) * 2 + 2 > g.size) continue;
    const size_t at = size_t(at16(g.data + n * 2));
    if (!at || at + 16 > g.size) continue;
    const uint8_t* q = g.data + at;
    Program p;
    p.volume = q[4];
    const int splits = old ? q[1] : at16(q + 2), swings = q[11];
    if (at + size_t(before) + size_t(swings) * 16 + size_t(splits) * 48 > g.size) continue;
    for (int i = 0; i < swings && i < 4; ++i) p.swings[i].read(q + (old ? before : 16) + i * 16);
    if (old) for (int i = 0; i < 16; ++i) p.groups.push_back({i, int8_t(q[18 + i * 8]), q[19 + i * 8], q[20 + i * 8], q[21 + i * 8]});
    q += before + swings * 16;
    for (int i = 0; i < splits; ++i, q += 48) {
      Split s;
      s.bendRange = q[2], s.low = q[4], s.high = q[5], s.softest = q[8], s.loudest = q[9], s.wave = old ? q[0x11] : at16(q + 0x12);
      const uint8_t* r = q - skip;
      s.tune = signed16(r + 0x14), s.transpose = int8_t(r[0x17]), s.volume = r[0x18], s.pan = r[0x19], s.group = r[0x1A];
      s.shape.read(q + 0x20);
      waves.insert(s.wave);
      p.splits.push_back(s);
    }
    out->programs[n] = std::move(p);
  }
  if (!sounds) return out;
  auto wave = [](const Part& table, int count, int n) -> const uint8_t* {
    if (n >= count || size_t(n) * 2 + 2 > table.size) return nullptr;
    const size_t at = size_t(at16(table.data + n * 2));
    return at && at + 48 <= table.size ? table.data + at : nullptr;
  };
  const uint32_t sound = at32(b.data() + 0x40);
  std::vector<uint8_t> other;
  const DseBanks::Place* from = &place;
  const std::vector<uint8_t>* head2 = &b;
  Part table = wavesPart->second;
  int64_t size = int64_t(at32(b.data() + 8)), length = sound;
  if (sound >> 16 == 0xAAAA) {
    from = banks.find(int(sound & 0xFFFF), place.path, {});
    if (!from || !(file = from->file) || !(size = head(*file, *from, other)) || other.size() < 0x50) return out;
    const auto more = partsOf(other, 0x50);
    const auto it = more.find("wavi");
    if (it == more.end()) return out;
    table = it->second, head2 = &other, length = at32(other.data() + 0x40);
  }
  // (The sound lies before the end mark, which takes sixteen bytes.)
  const auto all = partsOf(*head2, 0x50);
  int64_t start = -1;
  if (const auto it = all.find("pcmd"); it != all.end()) start = it->second.offset;
  if (start < 0) start = size - 16 - (length + 15) / 16 * 16;
  for (const int n : waves) if (const uint8_t* info = wave(table, at16(head2->data() + 12) == 0x0402 ? (*head2)[0x46] : at16(head2->data() + 0x46), n)) out->waves[n] = readWave(info, *file, from->offset + start, at16(head2->data() + 12) == 0x0402);
  return out;
}

} // namespace

struct DsePlayer::State {
  struct Held { int key, left; };  // a key that is down, and for how many ticks more
  struct Channel {
    const DseBank* bank = nullptr;
    const Program* program = nullptr;
    int bankNumber = 0, programNumber = -1;
    bool hold = false, slur = false;
    int volume = 100 << 16, volumeBy = 0, volumeTo = 0, volumeLeft = 0, express = 127;
    int pan = 64 << 16, panBy = 0, panTo = 0, panLeft = 0;
    int tune = 0, slide = 0, slideBy = 0, slideTo = 0, slideLeft = 0, detune = 0;
    int bend = 0, bendRange = 0, wheel = 0, loud = 127, lowKey = 0, highKey = 0, swing = 0;
    Swing swings[4];
    Shape shape;  // what the track itself says of the envelope: 128 and more is nothing
    std::vector<Held> held;
  };
  struct Track {
    std::vector<uint8_t> data;
    int channel = 0;
    size_t at = 0, loop = 0;
    bool on = false, loops = false;
    int octave = 4, hold = 127, last = 0, length = 0, lastKey = 0;
    int64_t wait = 0, pause = 0;
    struct Round { size_t from, end; int left, octave; };
    std::vector<Round> rounds;
    int64_t loopTick = -1, endTick = -1;
  };
  struct Wander {  // a swing at work
    Swing s;
    int64_t value = 0, amount = 0, by = 0, strength = 0, strengthBy = 0;
    int wait = 0, period = 0, left = 0, fade = 0;
    bool turned = false, started = false;
  };
  struct Voice {
    const Wave* wave = nullptr;  // null: free
    int channel = 0, group = 0, key = 0, rank = 0;
    int base = 0, bend = 0, range = 0, loud = 0, pan = 64;
    bool down = false;
    Shape shape;
    int state = 0, target = 0, level = 0;  // state: 2 stays, 3 attack, 4 hold, 5 decay, 6 slow fade, 7 release, 8 over
    int64_t amount = 0, by = 0, left = 0;
    Wander swings[4];
    double at = 0, step = 0;
    float l = -1, r = -1, toL = 0, toR = 0;
    bool ending = false;
    uint32_t value() const { return down ? uint32_t(rank) << 16 | 0x100 | uint32_t(level) : uint32_t(level); }
  };

  std::map<int, std::shared_ptr<DseBank>> banks;
  std::vector<Track> tracks, fresh;
  Channel channels[16];
  Voice voices[16];
  std::vector<std::pair<Voice, int>> tails;  // voices taken over, on their way out
  int64_t clock = 0, beat = 500000, ticks = 0;
  int songVolume = 127 << 16, songBy = 0, songTo = 0, songLeft = 0;
  uint32_t chance = 1;
  bool ok = false, dry = false;
  int inStep = kStep;  // how much of the step has sounded
  int64_t produced = 0, length = 0, loopStart = -1, stopAt = -1, fadeFrom = -1, fade = 0;

  int random() { return int((chance = chance * 1103515245u + 12345u) >> 16 & 0x7FFF); }
  void start() {
    tracks = fresh;
    for (Channel& c : channels) c = {}, c.shape.first = c.shape.attack = c.shape.decay = c.shape.sustain = c.shape.hold = c.shape.fade = c.shape.release = 255;
    for (Voice& v : voices) v = {};
    tails.clear();
    clock = 0, beat = 500000, ticks = 0, songVolume = 127 << 16, songLeft = 0, chance = 1, inStep = kStep, produced = 0;
  }
  bool playing() const { return std::any_of(tracks.begin(), tracks.end(), [](const Track& t) { return t.on; }); }

  // -- envelopes
  void aim(Voice& v, int target, int time) {
    v.target = target;
    if (time == 127) { v.by = 0, v.left = INT64_MAX / 2; return; }
    time = std::clamp(time, 0, 127);
    v.left = (v.shape.times ? int64_t(kTimes[time]) * v.shape.times : int64_t(kLongTimes[time])) * 1000 / kStepTime;
    v.by = v.left ? ((int64_t(target) << 23) - v.amount) / v.left : 0;
  }
  void open(Voice& v) {
    const Shape& s = v.shape;
    v.down = true;
    if (!s.on) { v.state = 0, v.amount = int64_t(127) << 23, v.level = 127; return; }
    if (s.attack) { v.amount = int64_t(s.first) << 23, v.state = 3, aim(v, 127, s.attack); return; }
    v.amount = int64_t(127) << 23;
    if (s.hold) v.state = 4, aim(v, 127, s.hold);
    else if (s.decay) v.state = 5, aim(v, s.sustain, s.decay);
    else v.state = 6, aim(v, 0, s.fade);
  }
  void close(Voice& v) {
    if (!v.down) return;
    v.down = false;
    v.state = 7, aim(v, 0, v.shape.on ? v.shape.release : 0);
  }
  void evolve(Voice& v) {
    if (v.state > 2) {
      if (v.left > 0) {
        v.amount = std::clamp<int64_t>(v.amount + v.by, 0, 0x3FFFFFFF);
        --v.left;
      } else {
        const Shape& s = v.shape;
        v.amount = int64_t(v.target) << 23;
        bool done = false;
        if (v.state == 3 && s.hold) v.state = 4, aim(v, 127, s.hold), done = true;
        if (!done && (v.state == 3 || v.state == 4)) {
          if (s.decay) v.state = 5, aim(v, s.sustain, s.decay), done = true;
          else v.amount = int64_t(s.sustain) << 23, v.state = 5;
        }
        if (!done && v.state == 5) {
          if (s.fade) v.state = 6, aim(v, 0, s.fade);
          else v.state = 2;
        } else if (!done && v.state == 6) v.state = 2;
        else if (!done && v.state == 7) v.state = 8, v.amount = 0;
      }
    }
    v.level = int(v.amount >> 23);
  }
  // -- swings
  void begin(Wander& w, const Swing& s, int wheel) {
    w = {}, w.s = s;
    if (!s.on) return;
    constexpr int64_t kWhole = 0x1000000;
    if (s.on == 1) {
      w.wait = int(int64_t(s.delay) * 1000 / kStepTime), w.fade = int(int64_t(s.fade) * 1000 / kStepTime);
      if (w.fade) w.strengthBy = kWhole / w.fade;
      else w.strength = kWhole;
    } else w.strength = (int64_t(wheel) << 8) / 127 << 16;
    w.period = s.period ? std::max(1, int(int64_t(s.period) * 1000 / kStepTime)) : 0;
    w.amount = int64_t(s.depth) << 10;
    if (w.period) w.by = w.amount / w.period;
  }
  int64_t shapeOf(Wander& w) {
    switch (w.s.shape) {
      case 0: if (!w.left) w.left = w.period, w.value = w.value ? 0 : w.amount; break;
      case 1: if (!w.left) w.left = w.period, w.value = w.turned ? -w.amount : w.amount, w.turned = !w.turned; break;
      case 2:
        if (!w.left) { w.left = w.period; if (w.started) w.by = -w.by; w.started = true; }
        w.value += w.by;
        break;
      case 3:
        if (!w.left) { w.left = w.started ? w.period : std::max(1, w.period / 2); if (w.started) w.by = -w.by; w.started = true; }
        w.value += w.by;
        break;
      case 4: if (w.left) w.value += w.by; else w.left = w.period, w.value = 0; break;
      case 5: if (w.left) w.value -= w.by; else w.left = w.period, w.value = w.amount; break;
      case 6: if (!w.left) w.left = w.period, w.value = (w.amount >> 16) * random(); break;
      default: if (!w.left) w.left = w.period, w.value = (w.amount >> 15) * random() - (w.amount >> 1); break;
    }
    if (w.left > 0) --w.left;
    return w.value;
  }
  void swing(Voice& v, int* out) {
    for (Wander& w : v.swings) {
      if (!w.s.on) continue;
      if (w.wait) { --w.wait; continue; }
      const int64_t x = shapeOf(w) >> 8;
      if (w.fade) { if (--w.fade == 0) w.strength = 0x1000000; else w.strength += w.strengthBy; }
      if (w.s.what >= 1 && w.s.what <= 3) out[w.s.what] += int(x * (w.strength >> 8) >> 16);
    }
  }

  // -- notes
  void take(Voice& v) {  // (what still sounds of it goes out in a moment)
    if (v.wave && !dry && v.l + v.r > 0.001f) { tails.emplace_back(v, 200); tails.back().first.toL = tails.back().first.toR = 0; }
    v = {};
  }
  Voice* place(int channel, const Group& g) {
    const int most = std::min(g.to, 15);
    if (g.number > 0 && g.most >= 0) {
      int count = 0;
      Voice* least = nullptr;
      for (int i = g.from; i <= most && count < g.most; ++i) {
        Voice& v = voices[i];
        if (!v.wave || v.channel != channel || v.group != g.number) continue;
        ++count;
        if (!least || v.value() < least->value()) least = &v;
      }
      if (count >= g.most && least) { take(*least); return least; }
    }
    uint32_t bound = uint32_t(g.rank) << 16 | 0x1FF;
    Voice* best = nullptr;
    for (int i = g.from; i <= most; ++i) {
      Voice& v = voices[i];
      if (!v.wave) { v = {}; return &v; }
      if (v.value() < bound) bound = v.value(), best = &v;
    }
    if (best) take(*best);
    return best;
  }
  void note(int index, int key, int velocity) {
    Channel& c = channels[index];
    if (!c.program || !c.bank) return;
    const int off = c.detune ? c.detune - int(int64_t(random()) * c.detune * 2 >> 15) : 0;
    for (const Split& s : c.program->splits) {
      if (key < s.low || key > s.high || velocity < s.softest || velocity > s.loudest) continue;
      const auto wave = c.bank->waves.find(s.wave);
      if (wave == c.bank->waves.end() || wave->second.data.empty()) continue;
      const std::vector<Group>& groups = c.program->groups.empty() ? c.bank->groups : c.program->groups;
      const Group& g = groups[size_t(s.group) < groups.size() ? size_t(s.group) : 0];
      Voice* v = place(index, g);
      if (!v) continue;
      v->wave = &wave->second, v->channel = index, v->group = g.number, v->key = key, v->rank = g.rank;
      v->base = off + s.tune + s.transpose * 256, v->pan = s.pan;
      v->loud = velocity * c.program->volume * s.volume / 16129 * c.loud / 127;
      v->range = c.bendRange ? c.bendRange : s.bendRange, v->bend = c.bend * 256 * v->range / 8192;
      v->shape = s.shape, v->shape.on = 1;
      auto own = [](int& a, int b) { if (b >= 0 && b < 128) a = b; };
      own(v->shape.first, c.shape.first), own(v->shape.attack, c.shape.attack), own(v->shape.decay, c.shape.decay), own(v->shape.sustain, c.shape.sustain);
      own(v->shape.hold, c.shape.hold), own(v->shape.fade, c.shape.fade), own(v->shape.release, c.shape.release);
      for (int i = 0; i < 4; ++i) begin(v->swings[i], c.swings[i], c.wheel);
      open(*v);
    }
  }
  void let(int channel, int key) { for (Voice& v : voices) if (v.wave && v.channel == channel && v.key == key) close(v); }

  // -- tracks
  void bankOf(Channel& c, int number) {
    c.bankNumber = number;
    const auto it = banks.find(number);
    c.bank = it != banks.end() ? it->second.get() : nullptr;
    programOf(c, c.programNumber);
  }
  void programOf(Channel& c, int number) {
    c.programNumber = number, c.program = nullptr;
    if (!c.bank) return;
    if (const auto it = c.bank->programs.find(number); it != c.bank->programs.end()) {
      c.program = &it->second, c.bendRange = 0;
      for (int i = 0; i < 4; ++i) c.swings[i] = c.program->swings[i];
    }
    c.shape.first = c.shape.attack = c.shape.decay = c.shape.sustain = c.shape.hold = c.shape.fade = c.shape.release = 255;
  }
  void bend(int index) { for (Voice& v : voices) if (v.wave && v.channel == index) v.bend = channels[index].bend * 256 * v.range / 8192; }
  static void sweep(int& now, int& by, int& to, int& left, int target, int time) {
    to = target << 16, left = time;
    if (!time) now = to;
    else if (to == now) left = 0;
    else by = (to - now) / time;
  }
  static void on(int& now, int by, int to, int& left) { if (left > 0) now = --left ? now + by : to; }

  void run(Track& t) {
    Channel& c = channels[t.channel];
    int guard = 0;
    while (t.on && !t.wait && ++guard < 100000) {
      auto byte = [&]() -> int { return t.at < t.data.size() ? t.data[t.at++] : 0; };
      auto word = [&]() { const int a = byte(); return a | byte() << 8; };
      if (t.at >= t.data.size()) { t.on = false; break; }
      const int e = byte();
      if (e < 0x80) {
        const int p = byte();
        t.octave = int8_t(t.octave + (p >> 4 & 3) - 2);
        int key = (t.octave * 12 + (p & 15)) & 255;
        if (const int more = p >> 6) {
          t.length = 0;
          for (int i = 0; i < more; ++i) t.length = t.length << 8 | byte();
        }
        const int written = key, length = int(int64_t(t.length) * t.hold / 127);
        if (!dry) {
          if (c.slur) {
            for (Held& h : c.held) if (h.key == t.lastKey) { h = {key, length}; break; }
            for (Voice& v : voices) if (v.wave && v.channel == t.channel && v.key == t.lastKey) v.key = key;
          } else {
            if (const auto it = std::find_if(c.held.begin(), c.held.end(), [&](const Held& h) { return h.key == key; }); it != c.held.end()) c.held.erase(it), let(t.channel, key);
            c.slide = 0;
            if (c.highKey) key = c.lowKey + int(int64_t(c.highKey - c.lowKey + 1) * random() >> 15);
            c.held.push_back({key, length});
            note(t.channel, key, e);
          }
        }
        t.lastKey = written, c.slur = false;
        continue;
      }
      if (e < 0x90) { t.wait = t.pause = kPauses[e - 0x80]; continue; }
      switch (e) {
        case 0x90: t.wait = t.pause; break;
        case 0x91: t.wait = t.pause = std::max<int64_t>(0, t.pause + int8_t(byte())); break;
        case 0x92: t.wait = t.pause = byte(); break;
        case 0x93: t.wait = t.pause = word(); break;
        case 0x94: { const int a = word(); t.wait = t.pause = a | byte() << 16; break; }
        case 0x95: {
          const int n = byte();
          if (std::any_of(std::begin(voices), std::end(voices), [&](const Voice& v) { return v.wave && v.channel == t.channel && v.level; })) t.wait = std::max(n, 1), t.at -= 2;
          break;
        }
        case 0x98:
          if (t.endTick < 0) t.endTick = ticks;
          // (A round without a pause in it would never end.)
          if (t.loops && ticks > t.loopTick) t.at = t.loop, t.loopTick = ticks;
          else t.on = false, --t.at;
          break;
        case 0x99: t.loop = t.at, t.loops = true, t.loopTick = ticks; break;
        case 0x9C: { const int n = byte(); if (t.rounds.size() < 8) t.rounds.push_back({t.at, 0, n, t.octave}); break; }
        case 0x9D:
          if (!t.rounds.empty()) {
            auto& r = t.rounds.back();
            if (--r.left <= 0) t.rounds.pop_back();
            else r.end = t.at, t.octave = r.octave, t.at = r.from;
          }
          break;
        case 0x9E: if (!t.rounds.empty() && t.rounds.back().left == 1 && t.rounds.back().end) t.at = t.rounds.back().end, t.rounds.pop_back(); break;
        case 0xA0: t.octave = byte(); break;
        case 0xA1: t.octave += int8_t(byte()); break;
        case 0xA4: case 0xA5: beat = 60000000 / std::max(byte(), 1); break;
        case 0xA8: { const int high = byte(); bankOf(c, high << 8 | byte()); break; }
        case 0xA9: bankOf(c, (c.bankNumber & 0xFF) | byte() << 8); break;
        case 0xAA: bankOf(c, (c.bankNumber & 0xFF00) | byte()); break;
        case 0xAB: byte(); break;
        case 0xAC: programOf(c, byte()); break;
        case 0xAF: { const int ms = word(); sweep(songVolume, songBy, songTo, songLeft, byte(), ms ? std::max<int>(1, int(ms * 1000LL / kStepTime)) : 0); break; }
        case 0xB0: c.shape.first = c.shape.attack = c.shape.decay = c.shape.sustain = c.shape.hold = c.shape.fade = c.shape.release = 255; break;
        case 0xB1: c.shape.first = byte(); break;
        case 0xB2: c.shape.attack = byte(); break;
        case 0xB3: c.shape.hold = byte(); break;
        case 0xB4: { const int a = byte(), b = byte(); if (a != 255) c.shape.decay = a; if (b != 255) c.shape.sustain = b; break; }
        case 0xB5: c.shape.fade = byte(); break;
        case 0xB6: c.shape.release = byte(); break;
        case 0xBC: t.hold = byte(); break;
        case 0xBE:
          c.wheel = int8_t(byte());
          for (Voice& v : voices) if (v.wave && v.channel == t.channel) for (Wander& w : v.swings) if (w.s.on == 3) w.strength = (int64_t(c.wheel) << 8) / 127 << 16;
          break;
        case 0xBF:
          c.hold = byte() >= 0x40;
          if (!c.hold) for (size_t i = 0; i < c.held.size();) if (c.held[i].left <= 0) let(t.channel, c.held[i].key), c.held.erase(c.held.begin() + int64_t(i)); else ++i;
          break;
        case 0xC0: c.slur = true; break;
        case 0xC3: c.loud = std::min(byte(), 127); break;
        case 0xCB: case 0xD8: case 0xF8: byte(), byte(); break;
        case 0xD0: c.tune = int8_t(byte()) * 256; break;
        case 0xD1: c.tune += int8_t(byte()) * 256; break;
        case 0xD2: c.tune += int8_t(byte()) * 4; break;
        case 0xD3: c.tune += int16_t(word()); break;
        case 0xD4: { const int n = word(); if (!c.slur) c.slide = 0; const int to = int8_t(byte()) * 256 + (c.slide >> 16); sweep(c.slide, c.slideBy, c.slideTo, c.slideLeft, std::clamp(to, -32000, 32000), n); break; }
        case 0xD5: { const int a = byte(), b = byte(); c.lowKey = std::min(a, b), c.highKey = std::max(a, b); break; }
        case 0xD6: c.detune = int16_t(word()); break;
        case 0xD7: { const int high = byte(); c.bend = int16_t(high << 8 | byte()); bend(t.channel); break; }
        case 0xDB: c.bendRange = byte(); break;
        case 0xDC: case 0xE4: case 0xEC: case 0xF0: {
          Swing& s = c.swings[e == 0xDC ? 0 : e == 0xE4 ? 1 : e == 0xEC ? 2 : c.swing & 3];
          if (e != 0xF0) s.on = 1, s.what = e == 0xDC ? 1 : e == 0xE4 ? 2 : 3;
          s.depth = int16_t(word()), s.period = word(), s.shape = byte(), s.delay = s.fade = 0;
          break;
        }
        case 0xDD: case 0xE5: case 0xED: case 0xF1: { Swing& s = c.swings[e == 0xDD ? 0 : e == 0xE5 ? 1 : e == 0xED ? 2 : c.swing & 3]; s.delay = word(), s.fade = word(); break; }
        case 0xDF: case 0xE7: case 0xEF: { Swing& s = c.swings[e == 0xDF ? 0 : e == 0xE7 ? 1 : 2]; const int n = byte(); s.on = n == 2 ? 1 : n, s.what = n ? e == 0xDF ? 1 : e == 0xE7 ? 2 : 3 : 0; break; }
        case 0xE0: c.volume = int8_t(byte()) << 16, c.volumeLeft = 0; break;
        case 0xE1: c.volume = std::clamp((c.volume >> 16) + int8_t(byte()), 0, 127) << 16, c.volumeLeft = 0; break;
        case 0xE2: { const int n = word(); sweep(c.volume, c.volumeBy, c.volumeTo, c.volumeLeft, int8_t(byte()), n); break; }
        case 0xE3: c.express = byte(); break;
        case 0xE8: c.pan = std::min(byte(), 127) << 16, c.panLeft = 0; break;
        case 0xE9: c.pan = std::clamp((c.pan >> 16) + int8_t(byte()), 0, 127) << 16, c.panLeft = 0; break;
        case 0xEA: { const int n = word(); sweep(c.pan, c.panBy, c.panTo, c.panLeft, int8_t(byte()), n); break; }
        case 0xF2: {
          const int what = byte(), n = byte();
          Swing& s = c.swings[c.swing & 3];
          if (what == 1) c.swing = n;
          else if (what == 2) s.on = n;
          else if (what == 3) s.what = n;
          else if (what == 4) s.shape = n;
          else if (what == 5) s.depth = s.what == 2 ? n * -20 : s.what == 3 ? n * 20 : n * 10;
          else if (what == 6) s.period = n * 5;
          else if (what == 7) s.delay = n * 20;
          else if (what == 8) s.fade = n * 20;
          break;
        }
        case 0xF3: { c.swing = byte(); Swing& s = c.swings[c.swing & 3]; const int n = byte(); s.on = n == 2 ? 1 : n, s.what = byte(); break; }
        case 0xF6: byte(); break;
        default: t.on = false; break;  // (unknown to the driver: the track ends)
      }
    }
    if (t.on) --t.wait;
  }
  void tick() {
    for (int i = 0; i < 16; ++i) {
      Channel& c = channels[i];
      for (size_t k = 0; k < c.held.size();) {
        Held& h = c.held[k];
        if (--h.left <= 0) {
          h.left = 0;
          if (!c.hold && !c.slur) { let(i, h.key), c.held.erase(c.held.begin() + int64_t(k)); continue; }
        }
        ++k;
      }
      on(c.slide, c.slideBy, c.slideTo, c.slideLeft), on(c.volume, c.volumeBy, c.volumeTo, c.volumeLeft), on(c.pan, c.panBy, c.panTo, c.panLeft);
    }
    for (Track& t : tracks) if (t.on) run(t);
    ++ticks;
  }
  // A step of the driver's clock.
  void step() {
    on(songVolume, songBy, songTo, songLeft);
    clock += kStepTime * kTicks;
    while (clock > beat) tick(), clock -= beat;
    if (dry) return;
    for (Voice& v : voices) {
      if (!v.wave) continue;
      evolve(v);
      if (v.state == 8) { v.ending = true, v.toL = v.toR = 0; continue; }
      int by[4] = {};
      swing(v, by);
      const Channel& c = channels[v.channel];
      const int pitch = int16_t(c.tune + (c.slide >> 16) + v.base + v.key * 256 + v.bend + by[1]);
      const double rate = 32728.498 * std::exp2((pitch / 256.0 - 60) / 12), timer = std::floor(16756991 / std::max(rate, 256.0));
      v.step = 16756991 / std::max(timer, 1.0) / kRate;
      const int all = int(int64_t(c.volume >> 16) * c.express * (songVolume >> 16) / 16129), loud = std::clamp(v.loud + (by[2] >> 6), 0, 127) * all * v.level / 8032;
      const double amount = std::clamp(loud * loud >> 9, 0, 127) / 128.0;
      const int side = std::clamp(v.pan - 64 + (c.pan >> 16) + (by[3] >> 6), 0, 127);
      v.toL = float(amount * (128 - side) / 128), v.toR = float(amount * side / 128);
    }
  }

  void sound(Voice& v, int n, float* mix) {
    const Wave& w = *v.wave;
    const bool rounds = w.loopEnd > w.loopStart;
    const double end = double(w.data.size()), span = double(w.loopEnd - w.loopStart);
    if (v.l < 0) v.l = v.toL, v.r = v.toR;
    if (!mix) {
      v.at += v.step * n, v.l = v.toL, v.r = v.toR;
      if (v.at >= end) { if (rounds) v.at = double(w.loopStart) + std::fmod(v.at - double(w.loopStart), span); else v.wave = nullptr; }
      if (v.ending) v.wave = nullptr;
      return;
    }
    const int64_t size = int64_t(w.data.size());
    auto value = [&](int64_t i) -> float {
      if (i >= size) { if (!rounds) return 0; i = w.loopStart + (i - w.loopStart) % (w.loopEnd - w.loopStart); }
      return i < 0 ? 0 : w.data[size_t(i)];
    };
    for (int i = 0; i < n; ++i) {
      if (v.at >= end) {
        if (!rounds) { v.wave = nullptr; return; }
        v.at = double(w.loopStart) + std::fmod(v.at - double(w.loopStart), span);
      }
      const int64_t j = int64_t(v.at);
      const float t = float(v.at - double(j)), a = value(j - 1), b = value(j), d = value(j + 1), e = value(j + 2);
      const float x = b + 0.5f * t * (d - a + t * (2 * a - 5 * b + 4 * d - e + t * (3 * (b - d) + e - a)));
      v.l += (v.toL - v.l) * 0.03f, v.r += (v.toR - v.r) * 0.03f;
      mix[i * 2] += x * v.l, mix[i * 2 + 1] += x * v.r;
      v.at += v.step;
    }
    if (v.ending && v.l + v.r < 0.0005f) v.wave = nullptr;
  }
  int advance(int frames, float* mix) {
    if (inStep >= kStep) step(), inStep = 0;
    const int n = std::min(frames, kStep - inStep);
    for (Voice& v : voices) if (v.wave) sound(v, n, mix);
    for (auto& [v, left] : tails) if (v.wave) { sound(v, n, mix); if ((left -= n) < -400) v.wave = nullptr; }
    tails.erase(std::remove_if(tails.begin(), tails.end(), [](const auto& t) { return !t.first.wave; }), tails.end());
    inStep += n, produced += n;
    return n;
  }
};

DsePlayer::DsePlayer(const std::vector<uint8_t>& song, const std::string& path, const DseBanks& banks, int loops, double fadeSeconds, bool sounds) : s_(std::make_unique<State>()) {
  State& s = *s_;
  if (song.size() < 0x80 || std::memcmp(song.data(), "smdl", 4) != 0) return;
  // The tracks; and which programs of which banks they use.
  std::map<int, std::set<int>> uses;
  std::map<int, std::pair<int, int>> last;  // each channel's bank and program
  size_t p = 0x40;
  while (p + 4 <= std::min<size_t>(song.size(), 0x100) && std::memcmp(song.data() + p, "trk ", 4) != 0) p += 4;
  while (p + 20 <= song.size() && std::memcmp(song.data() + p, "trk ", 4) == 0) {
    const size_t size = at32(song.data() + p + 12);
    if (size < 4 || p + 16 + size > song.size()) break;
    State::Track t;
    t.channel = song[p + 17] & 15, t.on = true;
    t.data.assign(song.data() + p + 20, song.data() + p + 16 + size);
    s.fresh.push_back(std::move(t));
    p += 16 + size, p += (4 - p % 4) % 4;
  }
  if (s.fresh.empty()) return;
  // Played once without sound: where every track begins again, and how far that is.
  s.dry = true;
  s.start();
  struct Lap { int64_t from, length; };
  std::vector<Lap> laps(s.tracks.size(), Lap{-1, -1});
  int64_t steps = 0;
  auto look = [&] {
    for (const State::Channel& c : s.channels) if (c.programNumber >= 0) uses[c.bankNumber].insert(c.programNumber);
  };
  // (A track's bank and program are named before its first note; nothing is lost by looking after every tick.)
  constexpr int64_t kMost = 100 * 60 * 30;
  std::vector<int64_t> loopTicks(s.tracks.size(), -1), first(s.tracks.size(), -1);
  int64_t longest = 0, from = 0;
  bool every = false;
  for (; steps < kMost && s.playing(); ++steps) {
    const int64_t before = s.ticks;
    s.step();
    if (s.ticks == before) continue;
    look();
    every = true;
    for (size_t i = 0; i < s.tracks.size(); ++i) {
      const State::Track& t = s.tracks[i];
      if (t.loopTick >= 0 && first[i] < 0) first[i] = t.loopTick;
      if (first[i] >= 0 && t.loopTick > first[i] && laps[i].length < 0) laps[i] = {first[i], t.loopTick - first[i]};
      if (t.on && laps[i].length < 0) every = false;
    }
    if (every) break;
  }
  bool rounds = false;
  for (const Lap& l : laps) if (l.length > 0) rounds = true, longest = std::max(longest, l.length), from = std::max(from, l.from);
  int64_t lap = longest;
  if (rounds) {
    // (Tracks of different lengths meet again after a common multiple; a song of more than fifteen minutes is cut after its longest track.)
    for (const Lap& l : laps) if (l.length > 0) {
      int64_t a = lap, b = l.length;
      while (b) { const int64_t c = a % b; a = b, b = c; }
      if (lap / a * l.length <= 48 * 2 * 60 * 15) lap = lap / a * l.length;
    }
    s.start();
    int64_t startAt = -1;
    for (steps = 0; steps < kMost; ++steps) {
      s.step();
      if (startAt < 0 && s.ticks > from) startAt = steps;
      if (s.ticks > from + lap) break;
    }
    s.loopStart = std::max<int64_t>(startAt, 0) * kStep, s.length = steps * kStep;
  } else s.length = steps * kStep + kRate * 2;
  for (auto& [number, programs] : uses) {
    if (const DseBanks::Place* place = banks.find(number, path, dseLabel(song.data(), song.size()))) if (auto bank = readBank(banks, *place, programs, sounds)) s.banks[number] = std::move(bank);
  }
  s.dry = false;
  s.start();
  s.ok = s.length > 0 && !s.banks.empty();
  if (s.loopStart < 0) s.stopAt = s.length;
  else if (loops > 0) s.fadeFrom = s.loopStart + (s.length - s.loopStart) * loops, s.fade = int64_t(fadeSeconds * kRate), s.stopAt = s.fadeFrom + s.fade;
}
DsePlayer::~DsePlayer() = default;
bool DsePlayer::ok() const { return s_->ok; }
int64_t DsePlayer::position() const { return s_->produced; }
void DsePlayer::measure(int64_t& length, int64_t& loopStart, int64_t& loopEnd) const {
  length = s_->length, loopStart = s_->loopStart, loopEnd = s_->loopStart >= 0 ? s_->length : -1;
}
int DsePlayer::render(int16_t* stereo, int frames) {
  State& s = *s_;
  if (!s.ok) return 0;
  int written = 0;
  while (written < frames && (s.stopAt < 0 || s.produced < s.stopAt)) {
    float mix[kStep * 2] = {};
    const int64_t before = s.produced;
    const int n = s.advance(std::min(frames - written, kStep), mix);
    for (int i = 0; i < n; ++i) {
      double gain = 1;
      if (s.fadeFrom >= 0 && s.fade > 0 && before + i > s.fadeFrom) gain *= std::max(0.0, 1.0 - double(before + i - s.fadeFrom) / double(s.fade));
      for (int c = 0; c < 2; ++c) {
        // (Some games mix louder than the DS can put out: the highest peaks are rounded rather than cut.)
        double x = std::fabs(double(mix[i * 2 + c]));
        if (x > 0.85) x = 0.85 + 0.15 * std::tanh((x - 0.85) / 0.15);
        stereo[(written + i) * 2 + c] = int16_t(std::copysign(x, double(mix[i * 2 + c])) * gain * 32767);
      }
    }
    written += n;
  }
  return written;
}
void DsePlayer::seek(int64_t sample) {
  State& s = *s_;
  if (!s.ok) return;
  if (s.stopAt >= 0) sample = std::min(sample, s.stopAt);
  if (sample < s.produced) s.start();
  while (s.produced < sample) s.advance(int(std::min<int64_t>(sample - s.produced, kStep)), nullptr);
}

} // namespace gamemusic
