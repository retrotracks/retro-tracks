// FastTracker 2's songs: instruments of up to 16 samples with envelopes for volume and place, patterns of any number of
// rows, a volume column of its own. Periods are either even steps of a 64th of a semitone or the Amiga's.
#include "xm.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <utility>
#include <vector>

namespace gamemusic {
namespace {

int le16(const uint8_t* p) { return p[0] | p[1] << 8; }
uint32_t le32(const uint8_t* p) { return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24; }

struct Cell { uint8_t note = 0, instrument = 0, volume = 0, effect = 0, value = 0; };
struct Sample {
  std::vector<float> data;
  int64_t loopStart = 0, loopEnd = 0;  // none when equal
  int volume = 64, fine = 0, pan = 128, relative = 0;
};
struct Envelope {
  std::vector<std::pair<int, int>> points;
  int sustain = -1, loopStart = -1, loopEnd = -1;  // points
  bool on = false;
  double at(int tick) const {
    if (points.empty()) return 64;
    if (tick <= points.front().first) return points.front().second;
    for (size_t i = 1; i < points.size(); ++i) if (tick <= points[i].first) {
      const auto &a = points[i - 1], &b = points[i];
      return b.first > a.first ? a.second + double(b.second - a.second) * (tick - a.first) / (b.first - a.first) : b.second;
    }
    return points.back().second;
  }
  void step(int& tick, bool held) const {
    if (points.empty()) return;
    if (held && sustain >= 0 && size_t(sustain) < points.size() && tick == points[size_t(sustain)].first) return;
    if (tick < points.back().first) ++tick;
    if (loopStart >= 0 && loopEnd >= loopStart && size_t(loopEnd) < points.size() && tick >= points[size_t(loopEnd)].first
        && !(loopEnd == sustain && !held)) tick = points[size_t(loopStart)].first;
  }
};
struct Instrument {
  std::vector<Sample> samples;
  uint8_t keys[96] = {};
  Envelope volume, place;
  int shape = 0, sweep = 0, depth = 0, rate = 0, fade = 0;
};
struct Pattern { int rows = 64; std::vector<Cell> cells; };

} // namespace

struct XmSong {
  int channels = 0, restart = 0, speed = 6, tempo = 125;
  bool even = true;
  std::vector<int> order;
  std::vector<Pattern> patterns;
  std::vector<Instrument> instruments;  // from 1
};

std::shared_ptr<XmSong> xmSong(const uint8_t* b, size_t size) {
  if (size < 336 || std::memcmp(b, "Extended Module: ", 17) || le16(b + 58) != 0x104) return nullptr;
  const size_t head = le32(b + 60);
  auto m = std::make_shared<XmSong>();
  const int length = le16(b + 64), patterns = le16(b + 70), instruments = le16(b + 72);
  m->restart = le16(b + 66), m->channels = le16(b + 68), m->even = le16(b + 74) & 1;
  m->speed = std::clamp(le16(b + 76), 1, 31), m->tempo = std::clamp(le16(b + 78), 32, 255);
  if (length < 1 || length > 256 || m->channels < 1 || m->channels > 64 || patterns > 256 || instruments > 256 || head < 20 + size_t(length) || head > 4096) return nullptr;
  for (int i = 0; i < length; ++i) m->order.push_back(b[80 + i]);
  size_t p = 60 + head;
  for (int i = 0; i < patterns; ++i) {
    if (p + 9 > size) return nullptr;
    Pattern t;
    t.rows = le16(b + p + 5);
    const size_t packed = size_t(le16(b + p + 7)), from = p + le32(b + p);
    if (t.rows < 1 || t.rows > 256 || from < p + 9 || from + packed > size) return nullptr;
    t.cells.resize(size_t(t.rows) * size_t(m->channels));
    size_t q = from;
    const size_t end = from + packed;
    for (size_t k = 0; k < t.cells.size() && q < end; ++k) {
      Cell& c = t.cells[k];
      uint8_t* const fields[5] = {&c.note, &c.instrument, &c.volume, &c.effect, &c.value};
      const int has = b[q] & 0x80 ? b[q++] : 0x1F;
      for (int f = 0; f < 5; ++f) if ((has >> f & 1) && q < end) *fields[f] = b[q++];
    }
    m->patterns.push_back(std::move(t));
    p = end;
  }
  m->instruments.emplace_back();
  for (int i = 0; i < instruments; ++i) {
    if (p + 29 > size) return nullptr;
    const size_t whole = le32(b + p);
    const int samples = le16(b + p + 27);
    if (whole < 29 || p + whole > size || samples > 16) return nullptr;
    Instrument n;
    size_t q = p + whole, each = 40;
    if (samples) {
      if (whole < 241) return nullptr;
      const uint8_t* h = b + p;
      each = le32(h + 29);
      if (each < 40 || each > 256 || q + each * size_t(samples) > size) return nullptr;
      std::memcpy(n.keys, h + 33, 96);
      const std::pair<Envelope*, int> both[2] = {{&n.volume, 0}, {&n.place, 1}};
      for (const auto& [e, k] : both) {
        for (int j = 0; j < std::min<int>(h[225 + k], 12); ++j) e->points.emplace_back(le16(h + 129 + k * 48 + j * 4), std::min(64, le16(h + 131 + k * 48 + j * 4)));
        const int kind = h[233 + k];
        e->on = (kind & 1) && !e->points.empty();
        if (kind & 2) e->sustain = h[227 + k * 3];
        if (kind & 4) e->loopStart = h[228 + k * 3], e->loopEnd = h[229 + k * 3];
      }
      n.shape = h[235], n.sweep = h[236], n.depth = h[237], n.rate = h[238], n.fade = le16(h + 239);
    }
    size_t data = q + each * size_t(samples);
    for (int k = 0; k < samples; ++k) {
      const uint8_t* h = b + q + each * size_t(k);
      const size_t bytes = le32(h);
      Sample s;
      s.volume = std::min<int>(h[12], 64), s.fine = int8_t(h[13]), s.pan = h[15], s.relative = int8_t(h[16]);
      const bool wide = h[14] & 16;
      // (The last one may end a little short.)
      const size_t there = data < size ? std::min(bytes, size - data) : 0;
      if (there < bytes && !(i == instruments - 1 && there * 10 >= bytes * 9)) return nullptr;
      int last = 0;
      if (wide) for (size_t j = 0; j + 1 < there; j += 2) last = int16_t(last + le16(b + data + j)), s.data.push_back(float(last) / 32768);
      else for (size_t j = 0; j < there; ++j) last = int8_t(last + b[data + j]), s.data.push_back(float(last) / 128);
      const int64_t unit = wide ? 2 : 1, from = le32(h + 4) / unit, to = std::min<int64_t>(from + le32(h + 8) / unit, int64_t(s.data.size()));
      if ((h[14] & 3) && to > from + 1) {
        s.loopStart = from, s.loopEnd = to;
        s.data.resize(size_t(to));
        // (There and back again: the way back written out behind it.)
        if ((h[14] & 3) == 2) {
          for (int64_t j = to - 1; j >= from; --j) s.data.push_back(s.data[size_t(j)]);
          s.loopEnd = int64_t(s.data.size());
        }
      }
      n.samples.push_back(std::move(s));
      data += bytes;
    }
    m->instruments.push_back(std::move(n));
    p = data;
  }
  return m;
}

// The set: 1 or 3, 1, how many instruments, how many songs, how long the instruments are, where the rows begin and how long they are, where each song begins;
// the instruments (each with its sound behind it), the rows, the songs. A row is kept once and named by its place, -1 for an empty one: five bits for every
// channel, high bit first (note, instrument, effect, volume, value), then the bytes they announce.
struct XmSet {
  std::vector<uint8_t> bytes;
  bool old = false;          // the first form: a shorter head, 124 bytes for an instrument instead of 128
  bool plain = false;        // places written as FastTracker does, from 0 to 255, instead of from the middle
  uint32_t rows = 0, rowsSize = 0;
  std::vector<uint32_t> songs, instruments;
  size_t head() const { return old ? 124 : 128; }
};

bool xmSetHead(const uint8_t* h, int64_t size) {
  if ((h[0] != 1 && h[0] != 3) || h[1] != 1 || !h[2] || !h[3] || size < 0x150 || size > (16 << 20)) return false;
  const uint64_t first = 16 + uint64_t(h[3]) * 4, sound = le32(h + 4), rows = le32(h + 8), all = le32(h + 12);
  return first + sound == rows && sound >= uint64_t(h[2]) * 124 && all > 0 && rows + all + uint64_t(h[3]) * 0x30 <= uint64_t(size);
}

std::shared_ptr<XmSet> xmSet(std::vector<uint8_t> bytes) {
  if (bytes.size() < 16 || !xmSetHead(bytes.data(), int64_t(bytes.size()))) return nullptr;
  auto s = std::make_shared<XmSet>();
  s->bytes = std::move(bytes);
  const uint8_t* const b = s->bytes.data();
  const size_t size = s->bytes.size();
  s->old = b[0] == 1, s->rows = le32(b + 8), s->rowsSize = le32(b + 12);
  size_t p = 16 + size_t(b[3]) * 4;
  bool middle = true;
  for (int i = 0; i < b[2]; ++i) {
    if (p + s->head() > s->rows || b[p + 12] > 2 || uint64_t(le32(b + p)) * 4 > s->rows - p - s->head()) return nullptr;
    s->instruments.push_back(uint32_t(p));
    middle = middle && b[p + 15] == 128;
    p += s->head() + size_t(le32(b + p)) * 4;
  }
  if (p != s->rows) return nullptr;
  s->plain = s->old && middle;
  for (int i = 0; i < b[3]; ++i) {
    const uint32_t at = le32(b + 16 + i * 4);
    if (at < s->rows + s->rowsSize || size_t(at) + 0x2C > size || !b[at] || b[at] > 32 || !b[at + 1] || !b[at + 2]) return nullptr;
    s->songs.push_back(at);
  }
  return s;
}
size_t xmSetCount(const XmSet& set) { return set.songs.size(); }

namespace {

// The DS chip's 4-bit sound: the first word says where it begins.
void fourBit(const uint8_t* b, size_t bytes, std::vector<float>& out) {
  static const int kSteps[89] = {7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97, 107, 118, 130, 143, 157, 173, 190, 209, 230,
      253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796, 876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871,
      5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767};
  static const int kMoves[8] = {-1, -1, -1, -1, 2, 4, 6, 8};
  if (bytes < 4) return;
  int value = int16_t(le16(b)), step = std::min<int>(b[2], 88);
  out.reserve((bytes - 4) * 2);
  for (size_t i = 4; i < bytes; ++i) for (const int code : {b[i] & 15, b[i] >> 4}) {
    const int s = kSteps[step], move = (s >> 3) + (code & 1 ? s >> 2 : 0) + (code & 2 ? s >> 1 : 0) + (code & 4 ? s : 0);
    value = code & 8 ? std::max(-32767, value - move) : std::min(32767, value + move);
    step = std::clamp(step + kMoves[code & 7], 0, 88);
    out.push_back(float(value) / 32768);
  }
}

} // namespace

std::shared_ptr<XmSong> xmSetSong(const XmSet& set, size_t which) {
  if (which >= set.songs.size()) return nullptr;
  const uint8_t* const b = set.bytes.data();
  const size_t size = set.bytes.size();
  size_t p = set.songs[which];
  auto m = std::make_shared<XmSong>();
  m->channels = b[p], m->restart = b[p + 4], m->speed = std::clamp<int>(b[p + 5], 1, 31), m->tempo = std::clamp<int>(b[p + 6], 32, 255);
  const int patterns = b[p + 1], length = b[p + 2];
  p += 0x28;
  if (p + size_t(length) + 3 > size) return nullptr;
  for (int i = 0; i < length; ++i) m->order.push_back(b[p + size_t(i)]);
  if (m->restart >= length) m->restart = 0;
  p += size_t(length + 3) / 4 * 4;
  const size_t mask = size_t(m->channels * 5 + 7) / 8;
  std::vector<bool> used(set.instruments.size() + 1);
  for (int i = 0; i < patterns; ++i) {
    if (p + 4 > size) return nullptr;
    Pattern t;
    const uint32_t rows = le32(b + p);
    if (rows < 1 || rows > 256 || p + 4 + rows * 4 > size) return nullptr;
    t.rows = int(rows), t.cells.resize(rows * size_t(m->channels));
    for (uint32_t r = 0; r < rows; ++r) {
      const uint32_t at = le32(b + p + 4 + r * 4);
      if (at == 0xFFFFFFFFu) continue;
      if (at + mask > set.rowsSize) return nullptr;
      const uint8_t* const row = b + set.rows + at;
      const uint8_t* q = row + mask;
      const uint8_t* const end = b + set.rows + set.rowsSize;
      for (int c = 0; c < m->channels; ++c) {
        Cell& cell = t.cells[size_t(r) * size_t(m->channels) + size_t(c)];
        uint8_t* const fields[5] = {&cell.note, &cell.instrument, &cell.effect, &cell.volume, &cell.value};
        for (int f = 0; f < 5; ++f) {
          const int bit = c * 5 + f;
          if (!(row[bit / 8] >> (7 - bit % 8) & 1)) continue;
          if (q >= end) return nullptr;
          *fields[f] = *q++;
        }
        if (cell.instrument < used.size()) used[cell.instrument] = true;
      }
    }
    m->patterns.push_back(std::move(t));
    p += 4 + rows * 4;
  }
  m->instruments.emplace_back();
  for (size_t i = 0; i < set.instruments.size(); ++i) {
    Instrument n;
    if (used[i + 1]) {
      const uint8_t* const h = b + set.instruments[i];
      const uint8_t* const e = h + (set.old ? 20 : 24);
      const size_t bytes = size_t(le32(h)) * 4;
      const int form = h[12];
      const int64_t from = int32_t(le32(h + 4)), length = int32_t(le32(h + 8));
      Sample s;
      s.volume = std::min<int>(h[14], 64), s.pan = set.plain ? h[15] : uint8_t(h[15] + 128), s.fine = int8_t(h[16]), s.relative = int8_t(h[17]);
      n.fade = le16(h + (set.old ? 18 : 22));
      const uint8_t* const sound = h + set.head();
      if (form == 0) for (size_t j = 0; j < bytes; ++j) s.data.push_back(float(int8_t(sound[j])) / 128);
      else if (form == 1) for (size_t j = 0; j + 1 < bytes; j += 2) s.data.push_back(float(int16_t(le16(sound + j))) / 32768);
      else fourBit(sound, bytes, s.data);
      if (from >= 0 && length > 0) {
        const int64_t each = form == 0 ? 4 : form == 1 ? 2 : 8, first = std::max<int64_t>(from - (form == 2), 0) * each, last = std::min<int64_t>(first + length * each, int64_t(s.data.size()));
        if (last > first + 1) s.loopStart = first, s.loopEnd = last, s.data.resize(size_t(last));
      }
      for (const auto& [to, at] : {std::pair<Envelope*, const uint8_t*>{&n.volume, e}, {&n.place, e + 52}}) {
        for (int j = 0; j < std::min<int>(at[0], 12); ++j) to->points.emplace_back(le16(at + 4 + j * 4), std::min(64, le16(at + 6 + j * 4)));
        to->on = !to->points.empty();
        if (at[1] != 255) to->sustain = at[1];
        if (at[2] != 255 && at[3] != 255) to->loopStart = at[2], to->loopEnd = at[3];
      }
      n.samples.push_back(std::move(s));
    }
    m->instruments.push_back(std::move(n));
  }
  return m;
}

namespace {

// Rob Northen's packing, the second way: codes and data in one stream, bits from the top of each byte. Empty: not whole.
std::vector<uint8_t> rncTwo(const std::vector<uint8_t>& v) {
  if (v.size() < 20 || std::memcmp(v.data(), "RNC\2", 4) != 0) return v;
  const size_t size = size_t(v[4]) << 24 | size_t(v[5]) << 16 | size_t(v[6]) << 8 | v[7];
  if (size > (4 << 20)) return {};
  std::vector<uint8_t> out;
  out.reserve(size);
  size_t p = 18;
  int have = 0, now = 0;
  bool good = true;
  auto byte = [&]() -> int { return p < v.size() ? v[p++] : (good = false, 0); };
  auto bit = [&] {
    if (!have) now = byte(), have = 8;
    return now >> --have & 1;
  };
  auto far = [&] {
    int high = 0;
    if (bit()) {
      high = bit();
      if (bit()) {
        high = high << 1 | bit() | 4;
        if (!bit()) high = high << 1 | bit();
      } else if (!high) {
        high = bit() + 2;
      }
    }
    return (high << 8 | byte()) + 1;
  };
  bit(), bit();
  while (good) {
    if (!bit()) {
      out.push_back(uint8_t(byte()));
      continue;
    }
    int count, back;
    if (bit()) {
      if (!bit()) {
        count = 2, back = byte() + 1;
      } else if (!bit()) {
        count = 3, back = far();
      } else {
        count = byte() + 8;
        if (count == 8) {
          if (bit()) continue;
          break;
        }
        back = far();
      }
    } else {
      count = 4 + bit();
      if (bit()) {
        count = (count - 1) << 1 | bit();
        if (count == 9) {
          int more = 0;
          for (int i = 0; i < 4; ++i) more = more << 1 | bit();
          for (int i = 0; i < (more + 3) * 4; ++i) out.push_back(uint8_t(byte()));
          continue;
        }
      }
      back = far();
    }
    if (size_t(back) > out.size() || out.size() + size_t(count) > size) return {};
    for (int i = 0; i < count; ++i) out.push_back(out[out.size() - size_t(back)]);
  }
  return good && out.size() == size ? out : std::vector<uint8_t>{};
}

// One sample archive of a sound archive: where each of its samples lies.
struct Waves { size_t at = 0, size = 0; std::vector<uint32_t> each; };
std::vector<Waves> wavesOf(const std::vector<uint8_t>& a) {
  std::vector<Waves> all;
  auto word = [&](size_t at) -> uint32_t { return at + 4 <= a.size() ? le32(&a[at]) : 0; };
  if (a.size() < 0x40 || std::memcmp(a.data(), "SDAT", 4) != 0) return all;
  const size_t info = word(0x18), files = word(0x20), list = info + word(info + 8 + 4 * 3);
  if (!info || !files || list == info) return all;
  const uint32_t count = word(list);
  for (uint32_t i = 0; i < std::min<uint32_t>(count, 1000); ++i) {
    Waves w;
    if (const uint32_t record = word(list + 4 + i * 4)) {
      const size_t entry = files + 12 + size_t(word(info + record) & 0xFFFF) * 16;
      w.at = word(entry), w.size = word(entry + 4);
      if (w.at + w.size > a.size() || w.size < 0x3C || std::memcmp(&a[w.at], "SWAR", 4) != 0) {
        w = {};
      } else {
        for (uint32_t k = 0; k < std::min<uint32_t>(word(w.at + 0x38), 1000); ++k) {
          const uint32_t at = word(w.at + 0x3C + k * 4);
          w.each.push_back(at + 12 <= w.size ? at : 0);
        }
      }
    }
    all.push_back(std::move(w));
  }
  return all;
}

} // namespace

bool lsSongHead(const uint8_t* h, int64_t size) { return size >= 16 && size < (1 << 20) && (std::memcmp(h, "LS_SOUND", 8) == 0 || std::memcmp(h, "RNC\2", 4) == 0); }

// 0x28: channels, 0x34: how long the order is (255: as far as it is filled), 0x138: patterns, rows, restart, tempo, speed, the order (256 bytes) and each
// pattern's place; since the second version also how many rows each has. A pattern holds four columns a channel, each packed by itself (how often, what):
// note and instrument, one never used, volume and effect with its value, FastTracker's own.
std::shared_ptr<XmSong> lsSong(const std::vector<uint8_t>& packedSong, const std::vector<uint8_t>& packedInfo, const std::vector<uint8_t>& a) {
  const std::vector<uint8_t> v = rncTwo(packedSong), info = rncTwo(packedInfo);
  if (v.size() < 0x660 || std::memcmp(v.data(), "LS_SOUND", 8) != 0 || info.size() < 4096) return nullptr;
  auto m = std::make_shared<XmSong>();
  const uint32_t channels = le32(&v[0x28]), patterns = le32(&v[0x138]), rows = le32(&v[0x13C]);
  if (!channels || channels > 32 || !patterns || patterns > 255 || !rows || rows > 256) return nullptr;
  m->channels = int(channels), m->restart = v[0x140], m->tempo = std::clamp<int>(int(le32(&v[0x144])), 32, 255), m->speed = std::clamp<int>(int(le32(&v[0x148])), 1, 31);
  for (int i = 0; i < std::min<int>(v[0x34], 255) && v[0x14C + size_t(i)] < patterns; ++i) m->order.push_back(v[0x14C + size_t(i)]);
  if (m->order.empty()) return nullptr;
  if (size_t(m->restart) >= m->order.size()) m->restart = 0;
  bool second = v.size() > 0x760;
  for (size_t i = 0; i < 256 && second; ++i) second = i < patterns ? v[0x650 + i] > 0 : v[0x650 + i] == 0;
  const size_t base = second ? 0x750 : 0x650;
  std::vector<bool> used(129);
  bool sounds = false;
  for (uint32_t k = 0; k < patterns; ++k) {
    Pattern t;
    t.rows = second ? v[0x650 + k] : int(rows), t.cells.resize(size_t(t.rows) * channels);
    size_t p = base + le32(&v[0x24C + k * 4]);
    for (uint32_t c = 0; c < channels; ++c) {
      if (p + 20 > v.size()) return nullptr;
      uint32_t ends[5];
      for (int i = 0; i < 5; ++i) ends[i] = le32(&v[p + size_t(i) * 4]);
      const uint8_t* const b = &v[p] + 20;
      if (p + 20 + ends[4] > v.size() || ends[4] > v.size()) return nullptr;
      for (int f = 0; f < 4; ++f) {
        const uint32_t end = ends[f], width = f == 0 || f == 3 ? 2 : 1;
        uint32_t q = f ? ends[f - 1] : 0;
        if (q > end || end > ends[4]) return nullptr;
        for (size_t row = 0; q < end && b[q] && q + width < end;) {
          for (int n = b[q]; n > 0 && row < size_t(t.rows); --n, ++row) {
            Cell& cell = t.cells[row * channels + c];
            const uint8_t one = b[q + 1], two = width == 2 ? b[q + 2] : 0;
            if (f == 0) {
              if (one < 72) cell.note = uint8_t(one + 25), sounds = true;
              cell.instrument = two & 127;
              used[cell.instrument] = true;
            } else if (f == 2 && one) {
              cell.volume = uint8_t(0x10 + std::min(one - 1, 64));
            } else if (f == 3) {
              cell.effect = one, cell.value = two;
            }
          }
          q += 1 + width;
        }
      }
      p += 20 + ends[4];
    }
    m->patterns.push_back(std::move(t));
  }
  if (!sounds) return nullptr;
  // Which sample archive is this song's: the one whose samples have the rates and lengths its table tells (its lengths are those of the 16-bit originals).
  const size_t each = info.size() / 256;
  const std::vector<Waves> waves = wavesOf(a);
  const Waves* best = nullptr;
  double most = 0;
  int asked = 0;
  for (size_t i = 1; i < used.size(); ++i) asked += used[i];
  auto original = [&](size_t i) { return 8363 * std::pow(2, (int16_t(le16(&info[(i - 1) * each + 12])) + int16_t(le16(&info[(i - 1) * each + 4])) / 128.0) / 12); };
  for (const Waves& w : waves) {
    double fits = 0;
    for (size_t i = 1; i < used.size() && (i - 1) * each + 16 <= info.size(); ++i) {
      if (!used[i] || i > w.each.size() || !w.each[i - 1]) continue;
      const uint8_t* const s = &a[w.at + w.each[i - 1]];
      const double rate = le16(s + 2), frames = (le16(s + 6) + double(le32(s + 8))) * (s[0] == 0 ? 4 : s[0] == 1 ? 2 : 8), told = original(i), length = std::max(1u, le32(&info[(i - 1) * each]) / 2);
      if (rate <= 0 || frames <= 0) continue;
      if (std::abs(std::log2(rate / (told * frames / length))) < 0.03) fits += 1;
      else if (std::abs(std::log2(rate / told)) < 0.03 && frames <= length * 2 + 16) fits += 0.5;
    }
    if (fits > most) most = fits, best = &w;
  }
  if (!best || most * 2 < asked) return nullptr;
  m->instruments.emplace_back();
  for (size_t i = 1; i <= best->each.size() && i < used.size(); ++i) {
    Instrument n;
    const uint32_t at = best->each[i - 1];
    if (used[i] && at && (i - 1) * each + 16 <= info.size()) {
      const uint8_t* const s = &a[best->at + at];
      const uint8_t* const told = &info[(i - 1) * each];
      const size_t room = best->size - at - 12, start = size_t(le16(s + 6)) * 4, bytes = std::min(room, start + size_t(le32(s + 8)) * 4);
      Sample one;
      if (s[0] == 0) for (size_t j = 0; j < bytes; ++j) one.data.push_back(float(int8_t(s[12 + j])) / 128);
      else if (s[0] == 1) for (size_t j = 0; j + 1 < bytes; j += 2) one.data.push_back(float(int16_t(le16(s + 12 + j))) / 32768);
      else fourBit(s + 12, bytes, one.data);
      if (s[1]) {
        one.loopStart = s[0] == 0 ? int64_t(start) : s[0] == 1 ? int64_t(start / 2) : std::max<int64_t>(int64_t(start) - 4, 0) * 2, one.loopEnd = int64_t(one.data.size());
        if (one.loopEnd <= one.loopStart + 1) one.loopStart = one.loopEnd = 0;
      }
      // The sample's own rate is what note 24 plays.
      const double tuned = 12 * std::log2(std::max(1, le16(s + 2)) / 8363.0);
      one.relative = int(std::floor(tuned)), one.fine = std::clamp(int(std::lround((tuned - one.relative) * 128)), 0, 127);
      one.volume = std::min(le16(told + 6), 64), one.pan = each >= 20 ? std::min(255, le16(told + 16)) : 128;
      n.samples.push_back(std::move(one));
    }
    m->instruments.push_back(std::move(n));
  }
  return m;
}

namespace {

class Player final : public TrackerPlayer {
public:
  Player(std::shared_ptr<const XmSong> song, int loops, double fadeSeconds, bool straight) : m_(std::move(song)), straight_(straight) {
    if (!m_) return;
    // Played once without sound, until a row comes a second time.
    start();
    double time = 0;
    std::map<std::pair<int, int>, double> seen;
    while (!ended_ && time < double(kXmRate) * 60 * 30) {
      if (!tick_ && !delayed_ && !looping()) {
        const auto [it, fresh] = seen.emplace(std::make_pair(order_, row_), time);
        if (!fresh) { loopStart_ = int64_t(it->second); break; }
      }
      beat();
      time += next_;
    }
    length_ = int64_t(time);
    start();
    ok_ = length_ > 0;
    if (loopStart_ < 0) stopAt_ = length_ + kXmRate;
    else if (loops > 0) fadeFrom_ = loopStart_ + (length_ - loopStart_) * loops, fade_ = int64_t(fadeSeconds * kXmRate), stopAt_ = fadeFrom_ + fade_;
  }
  bool ok() const override { return ok_; }
  int64_t position() const override { return produced_; }
  void measure(int64_t& length, int64_t& loopStart, int64_t& loopEnd) const override {
    length = loopStart_ >= 0 ? length_ : length_ + kXmRate;
    loopStart = loopStart_, loopEnd = loopStart_ >= 0 ? length_ : -1;
  }
  int render(int16_t* stereo, int frames) override {
    if (!ok_) return 0;
    const double loud = 13000 / std::sqrt(std::max(4, m_->channels) / 6.0);
    int written = 0;
    while (written < frames && (stopAt_ < 0 || produced_ < stopAt_)) {
      float mix[256 * 2] = {};
      const int64_t before = produced_;
      const int n = step(std::min(frames - written, 256), mix);
      for (int i = 0; i < n; ++i) {
        double gain = loud;
        if (fadeFrom_ >= 0 && fade_ > 0 && before + i > fadeFrom_) gain *= std::max(0.0, 1.0 - double(before + i - fadeFrom_) / double(fade_));
        for (int c = 0; c < 2; ++c) stereo[(written + i) * 2 + c] = int16_t(std::clamp(mix[i * 2 + c] * gain, -32768.0, 32767.0));
      }
      written += n;
    }
    return written;
  }
  void seek(int64_t sample) override {
    if (!ok_) return;
    if (stopAt_ >= 0) sample = std::min(sample, stopAt_);
    if (sample < produced_) start();
    while (produced_ < sample) step(int(std::min<int64_t>(sample - produced_, 1 << 16)), nullptr);
  }

private:
  struct Channel {
    const Instrument* instrument = nullptr;
    const Sample* sample = nullptr;
    Cell cell;
    double at = 0, pitch = 0;
    double period = 0, target = 0, shown = 0;
    int note = 0, fine = 0;
    int volume = 0, heard = 0, pan = 128;
    bool on = false, held = false;
    int volumeAt = 0, placeAt = 0, fade = 32768, sway = 0, swept = 0;
    int slide = 0, up = 0, down = 0, porta = 0, vibratoSpeed = 0, vibratoDepth = 0, vibratoAt = 0, vibratoShape = 0;
    int tremoloSpeed = 0, tremoloDepth = 0, tremoloAt = 0, tremoloShape = 0, offset = 0, panSlide = 0, globalSlide = 0, retrigger = 0, count = 0;
    int fineUp = 0, fineDown = 0, fineLouder = 0, fineSofter = 0, tremor = 0, tremorAt = 0;
    int loopRow = 0, loopCount = 0;
    float left = 0, right = 0;
  };

  void start() {
    ch_.assign(size_t(m_->channels), {});
    order_ = row_ = tick_ = 0, speed_ = m_->speed, tempo_ = m_->tempo, global_ = 64, delay_ = 0, delayed_ = false;
    nextOrder_ = nextRow_ = loopTo_ = -1, ended_ = false, left_ = next_ = 0, produced_ = 0;
  }
  bool looping() const { return std::any_of(ch_.begin(), ch_.end(), [](const Channel& c) { return c.loopCount > 0; }); }
  const Pattern* pattern() const {
    const int p = m_->order[size_t(order_)];
    return size_t(p) < m_->patterns.size() ? &m_->patterns[size_t(p)] : nullptr;
  }

  // note: 0 = C of octave 0, whose neighbor 48 plays a sample at 8363 values a second.
  double periodOf(int note, int fine) const {
    return m_->even ? 7680.0 - note * 64 - fine / 2.0 : 1712.0 * std::pow(2.0, -(note - 48 + fine / 128.0) / 12);
  }
  double hertz(double period) const {
    if (m_->even) return 8363.0 * std::pow(2.0, (4608.0 - period) / 768);
    return period <= 0 ? 0 : 8363.0 * 1712 / period;
  }
  static double wave(int shape, int at) {  // -1 to 1
    at &= 255;
    switch (shape & 3) {
      case 0: return std::sin(at * 3.14159265358979 / 128);
      case 1: return at < 128 ? at / 128.0 : at / 128.0 - 2;
      default: return at < 128 ? 1 : -1;
    }
  }

  void fresh(Channel& c) {
    c.volumeAt = c.placeAt = 0, c.fade = 32768, c.held = true, c.swept = 0, c.sway = 0;
    if (c.vibratoShape < 4) c.vibratoAt = 0;
    if (c.tremoloShape < 4) c.tremoloAt = 0;
    c.count = 0, c.tremorAt = 0;
  }

  void rowStarts() {
    const Pattern* p = pattern();
    if (!p) return;
    for (size_t i = 0; i < ch_.size(); ++i) {
      Channel& c = ch_[i];
      c.cell = p->cells[size_t(row_) * ch_.size() + i];
      if (c.cell.effect == 14 && c.cell.value >> 4 == 13 && (c.cell.value & 15)) { c.shown = c.period, c.heard = c.volume; continue; }  // later
      begin(c);
      effect(c);
      c.shown = c.period, c.heard = c.volume;
    }
  }

  void begin(Channel& c) {
    const Cell& q = c.cell;
    const bool gliding = q.effect == 3 || q.effect == 5 || q.volume >> 4 == 15;
    const Instrument* n = q.instrument && q.instrument < m_->instruments.size() ? &m_->instruments[q.instrument] : nullptr;
    if (q.instrument) {
      if (!gliding || !c.sample) c.instrument = n;
    }
    if (q.note >= 1 && q.note <= 96 && c.instrument && !c.instrument->samples.empty()) {
      const size_t which = c.instrument->keys[q.note - 1];
      const Sample* s = which < c.instrument->samples.size() ? &c.instrument->samples[which] : nullptr;
      if (gliding && c.sample && c.on) {
        c.target = periodOf(std::clamp(q.note - 1 + c.sample->relative, 0, 118), c.sample->fine);
      } else {
        c.sample = s;
        c.on = s && !s->data.empty();
        if (s) {
          c.fine = q.effect == 14 && q.value >> 4 == 5 ? ((q.value & 15) - 8) * 16 : s->fine;
          c.note = std::clamp(q.note - 1 + s->relative, 0, 118);
          c.period = c.target = periodOf(c.note, c.fine);
          c.at = 0;
        }
      }
    } else if (q.note >= 1 && q.note <= 96) {
      c.on = false;
    }
    if (q.instrument && c.sample && c.instrument && q.note != 97) {
      c.volume = c.sample->volume, c.pan = c.sample->pan;
      fresh(c);
    }
    if (q.note == 97) keyOff(c);
    const int v = q.volume, y = v & 15;
    if (v >= 0x10 && v <= 0x50) c.volume = v - 0x10;
    else switch (v >> 4) {
      case 8: c.volume = std::max(0, c.volume - y); break;
      case 9: c.volume = std::min(64, c.volume + y); break;
      case 10: if (y) c.vibratoSpeed = y; break;
      case 11: if (y) c.vibratoDepth = y; break;
      case 12: c.pan = y * 17; break;
      case 15: if (y) c.porta = y * 16; break;
    }
  }
  void keyOff(Channel& c) {
    c.held = false;
    if (!c.instrument || !c.instrument->volume.on) c.volume = 0;
  }

  void effect(Channel& c) {
    const int v = c.cell.value, x = v >> 4, y = v & 15;
    switch (c.cell.effect) {
      case 1: if (v) c.up = v; break;
      case 2: if (v) c.down = v; break;
      case 3: if (v) c.porta = v; break;
      case 4: if (x) c.vibratoSpeed = x; if (y) c.vibratoDepth = y; break;
      case 5: case 6: case 10: if (v) c.slide = v; break;
      case 7: if (x) c.tremoloSpeed = x; if (y) c.tremoloDepth = y; break;
      case 8: c.pan = v; break;
      case 9:
        if (v) c.offset = v;
        if (c.cell.note && c.cell.note < 97 && c.sample) {
          c.at = c.offset * 256.0;
          if (c.at >= double(c.sample->data.size())) c.on = false;
        }
        break;
      case 11: nextOrder_ = v; if (nextRow_ < 0) nextRow_ = 0; break;
      case 12: c.volume = std::min(64, v); break;
      case 13: if (nextOrder_ < 0) nextOrder_ = order_ + 1; nextRow_ = x * 10 + y; break;
      case 14:
        switch (x) {
          case 1: if (y) c.fineUp = y; c.period -= c.fineUp * 4; break;
          case 2: if (y) c.fineDown = y; c.period += c.fineDown * 4; break;
          case 4: c.vibratoShape = y; break;
          case 6:
            if (!y) c.loopRow = row_;
            else if (!c.loopCount) c.loopCount = y, loopTo_ = c.loopRow;
            else if (--c.loopCount) loopTo_ = c.loopRow;
            break;
          case 7: c.tremoloShape = y; break;
          case 8: c.pan = y * 17; break;
          case 10: if (y) c.fineLouder = y; c.volume = std::min(64, c.volume + c.fineLouder); break;
          case 11: if (y) c.fineSofter = y; c.volume = std::max(0, c.volume - c.fineSofter); break;
          case 12: if (!y) c.volume = 0; break;
          case 14: if (!delayed_) delay_ = y; break;
        }
        break;
      case 15: if (v >= 32) tempo_ = v; else if (v) speed_ = v; break;
      case 16: global_ = std::min(64, v); break;
      case 17: if (v) c.globalSlide = v; break;
      case 20: if (!v) keyOff(c); break;
      case 21: c.volumeAt = v; break;
      case 25: if (v) c.panSlide = v; break;
      case 27: if (v) c.retrigger = v; break;
      case 29: if (v) c.tremor = v; break;
      case 33: if (x == 1) c.period -= y; else if (x == 2) c.period += y; break;
    }
  }

  static int slid(int now, int by, int most) { return by >> 4 ? std::min(most, now + (by >> 4)) : std::max(0, now - (by & 15)); }
  void glide(Channel& c) {
    if (c.period < c.target) c.period = std::min(c.target, c.period + c.porta * 4);
    else if (c.period > c.target) c.period = std::max(c.target, c.period - c.porta * 4);
  }

  void between(Channel& c) {
    const int v = c.cell.value, x = v >> 4, y = v & 15, w = c.cell.volume & 15;
    double shift = 0;
    int heard = -1;
    switch (c.cell.volume >> 4) {
      case 6: c.volume = std::max(0, c.volume - w); break;
      case 7: c.volume = std::min(64, c.volume + w); break;
      case 11: c.vibratoAt += c.vibratoSpeed * 4; shift = wave(c.vibratoShape, c.vibratoAt) * c.vibratoDepth * 8; break;
      case 13: c.pan = std::max(0, c.pan - w); break;
      case 14: c.pan = std::min(255, c.pan + w); break;
      case 15: glide(c); break;
    }
    switch (c.cell.effect) {
      case 0: if (v) { const int by = tick_ % 3 == 1 ? x : tick_ % 3 == 2 ? y : 0; shift = periodOf(c.note + by, c.fine) - periodOf(c.note, c.fine); } break;
      case 1: c.period = std::max(1.0, c.period - c.up * 4); break;
      case 2: c.period = std::min(m_->even ? 7680.0 : 32000.0, c.period + c.down * 4); break;
      case 3: glide(c); break;
      case 5: glide(c); c.volume = slid(c.volume, c.slide, 64); break;
      case 6: c.volume = slid(c.volume, c.slide, 64); [[fallthrough]];
      case 4: c.vibratoAt += c.vibratoSpeed * 4; shift = wave(c.vibratoShape, c.vibratoAt) * c.vibratoDepth * 8; break;
      case 7: c.tremoloAt += c.tremoloSpeed * 4; heard = std::clamp(c.volume + int(wave(c.tremoloShape, c.tremoloAt) * c.tremoloDepth * 4), 0, 64); break;
      case 10: c.volume = slid(c.volume, c.slide, 64); break;
      case 14:
        if (x == 9 && y && tick_ % y == 0) c.at = 0, c.on = c.sample && !c.sample->data.empty();
        else if (x == 12 && tick_ == y) c.volume = 0;
        else if (x == 13 && tick_ == y) begin(c);
        break;
      case 17: global_ = slid(global_, c.globalSlide, 64); break;
      case 20: if (tick_ == v) keyOff(c); break;
      case 25: c.pan = std::clamp(c.pan + (c.panSlide >> 4) - (c.panSlide & 15), 0, 255); break;
      case 27:
        if (const int every = c.retrigger & 15; every && ++c.count >= every) {
          c.count = 0, c.at = 0, c.on = c.sample && !c.sample->data.empty();
          static constexpr int kAdd[16] = {0, -1, -2, -4, -8, -16, 0, 0, 0, 1, 2, 4, 8, 16, 0, 0};
          const int how = c.retrigger >> 4;
          c.volume = std::clamp(how == 6 ? c.volume * 2 / 3 : how == 7 ? c.volume / 2 : how == 14 ? c.volume * 3 / 2 : how == 15 ? c.volume * 2 : c.volume + kAdd[how], 0, 64);
        }
        break;
      case 29: {
        const int on = (c.tremor >> 4) + 1, off = (c.tremor & 15) + 1;
        if (c.tremorAt++ % (on + off) >= on) heard = 0;
        break;
      }
    }
    c.shown = c.period + shift, c.heard = heard >= 0 ? heard : c.volume;
  }

  // One beat of the song: the row's start or what goes on within it. next_: how long it lasts, in values.
  void beat() {
    if (!tick_) { if (!delayed_) rowStarts(); }
    else for (Channel& c : ch_) between(c);
    for (Channel& c : ch_) {
      if (!c.sample || !c.instrument) { c.pitch = 0; continue; }
      const Instrument& n = *c.instrument;
      double sway = 0;
      if (n.depth && n.rate) {
        const double grown = n.sweep && c.swept < n.sweep ? double(c.swept++) / n.sweep : 1;
        c.sway += n.rate;
        static constexpr int kShapes[4] = {0, 2, 1, 1};
        sway = wave(kShapes[n.shape & 3], c.sway) * n.depth * grown * ((n.shape & 3) == 3 ? -1 : 1);
      }
      c.pitch = hertz(c.shown + sway) / kXmRate;
      double volume = c.heard / 64.0 * global_ / 64 * c.fade / 32768;
      if (n.volume.on) volume *= n.volume.at(c.volumeAt) / 64, n.volume.step(c.volumeAt, c.held);
      double pan = c.pan;
      if (n.place.on) pan += (n.place.at(c.placeAt) - 32) * (128 - std::abs(c.pan - 128)) / 32, n.place.step(c.placeAt, c.held);
      pan = std::clamp(pan / (straight_ ? 256 : 255), 0.0, 1.0);
      if (!c.held) c.fade = std::max(0, c.fade - n.fade);
      const double left = straight_ ? (1 - pan) * 1.41421356 : std::sqrt(1 - pan), right = straight_ ? pan * 1.41421356 : std::sqrt(pan);
      wantLeft_[size_t(&c - ch_.data())] = float(volume * left), wantRight_[size_t(&c - ch_.data())] = float(volume * right);
    }
    next_ = kXmRate * 2.5 / tempo_;
    if (++tick_ >= speed_) forward();
  }

  void forward() {
    tick_ = 0;
    if (delay_ > 0) { --delay_, delayed_ = true; return; }
    delayed_ = false;
    const Pattern* p = pattern();
    int row = row_ + 1, order = order_;
    if (loopTo_ >= 0) row = loopTo_;
    else if (nextOrder_ >= 0) order = nextOrder_, row = std::max(0, nextRow_);
    if (!p || (loopTo_ < 0 && nextOrder_ < 0 && row >= p->rows)) ++order, row = 0;
    if (order != order_) for (Channel& c : ch_) c.loopRow = 0;
    nextOrder_ = nextRow_ = loopTo_ = -1;
    if (order >= int(m_->order.size())) order = m_->restart < int(m_->order.size()) ? m_->restart : 0;
    order_ = order, row_ = row;
    if (const Pattern* now = pattern(); !now || row_ >= now->rows) row_ = 0;
  }

  int step(int frames, float* mix) {
    if (left_ < 1) beat(), left_ += next_;
    const int n = std::max(1, std::min(frames, int(left_)));
    for (size_t k = 0; k < ch_.size(); ++k) {
      Channel& c = ch_[k];
      const float left = c.on ? wantLeft_[k] : 0, right = c.on ? wantRight_[k] : 0;
      if (!c.on || !c.sample || c.pitch <= 0) { c.left = c.right = 0; continue; }
      const Sample& s = *c.sample;
      const bool loops = s.loopEnd > s.loopStart;
      const double size = double(s.data.size()), end = loops ? double(s.loopEnd) : size, period = double(s.loopEnd - s.loopStart);
      if (!mix) {
        c.at += c.pitch * n;
        if (loops && c.at >= end) c.at = double(s.loopStart) + std::fmod(c.at - double(s.loopStart), period);
        else if (c.at >= size) c.on = false;
        c.left = left, c.right = right;
        continue;
      }
      auto value = [&](int64_t i) -> float {
        if (loops && i >= s.loopEnd) i = s.loopStart + (i - s.loopStart) % (s.loopEnd - s.loopStart);
        return i >= 0 && i < int64_t(s.data.size()) ? s.data[size_t(i)] : 0;
      };
      for (int i = 0; i < n; ++i) {
        if (c.at >= end) {
          if (!loops) { c.on = false; break; }
          c.at = double(s.loopStart) + std::fmod(c.at - double(s.loopStart), period);
        }
        const int64_t j = int64_t(c.at);
        const float t = float(c.at - double(j)), a = value(j - 1), b = value(j), d = value(j + 1), e = value(j + 2);
        const float x = b + 0.5f * t * (d - a + t * (2 * a - 5 * b + 4 * d - e + t * (3 * (b - d) + e - a)));
        c.left += (left - c.left) * 0.02f, c.right += (right - c.right) * 0.02f;
        mix[i * 2] += x * c.left, mix[i * 2 + 1] += x * c.right;
        c.at += c.pitch;
      }
    }
    left_ -= n, produced_ += n;
    return n;
  }

  std::shared_ptr<const XmSong> m_;
  bool straight_ = false;
  std::vector<Channel> ch_;
  float wantLeft_[64] = {}, wantRight_[64] = {};
  int order_ = 0, row_ = 0, tick_ = 0, speed_ = 6, tempo_ = 125, global_ = 64, delay_ = 0;
  int nextOrder_ = -1, nextRow_ = -1, loopTo_ = -1;
  bool delayed_ = false, ended_ = false, ok_ = false;
  double left_ = 0, next_ = 0;
  int64_t produced_ = 0, length_ = 0, loopStart_ = -1, stopAt_ = -1, fadeFrom_ = -1, fade_ = 0;
};

} // namespace

std::unique_ptr<TrackerPlayer> xmPlayer(std::shared_ptr<const XmSong> song, int loops, double fadeSeconds, bool straight) {
  if (!song) return nullptr;
  return std::make_unique<Player>(std::move(song), loops, fadeSeconds, straight);
}

} // namespace gamemusic
