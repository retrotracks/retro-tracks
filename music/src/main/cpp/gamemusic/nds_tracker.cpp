// The DS games' library of Impulse Tracker songs. Ten tables of offsets, one behind the other: songs, instruments, samples, patterns, the samples'
// sound, envelopes, which note a key plays, which sample a key plays, the envelopes' ticks, the envelopes' levels. Everything is shared: a
// song names what it needs by its place in a table.
#include "it_song.h"

#include <algorithm>
#include <cstring>

namespace gamemusic {
namespace {

int at16(const uint8_t* p) { return p[0] | p[1] << 8; }
uint32_t at32(const uint8_t* p) { return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24; }

constexpr int kSteps[89] = {7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97, 107, 118, 130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796, 876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767};
constexpr int kNext[8] = {-1, -1, -1, -1, 2, 4, 6, 8};

// The DS's 4-bit sound: a block of four bytes says where it begins.
void unpack4(const uint8_t* p, size_t size, size_t samples, std::vector<float>& out) {
  if (size < 4) return;
  int value = int16_t(at16(p)), step = std::clamp(at16(p + 2) & 0x7F, 0, 88);
  out.reserve(samples);
  for (size_t i = 0; i < samples && 4 + i / 2 < size; ++i) {
    const int n = p[4 + i / 2] >> (i & 1 ? 4 : 0) & 15, by = kSteps[step];
    int d = by >> 3;
    if (n & 1) d += by >> 2;
    if (n & 2) d += by >> 1;
    if (n & 4) d += by;
    value = n & 8 ? std::max(value - d, -32767) : std::min(value + d, 32767);
    step = std::clamp(step + kNext[n & 7], 0, 88);
    out.push_back(float(value) / 32768);
  }
}

} // namespace

bool itLibraryHead(const uint8_t* b, size_t size, int64_t file) {
  if (size < 40 || at32(b) != 40) return false;
  for (int i = 1; i < 10; ++i) if (at32(b + i * 4) <= at32(b + i * 4 - 4) || at32(b + i * 4) % 4) return false;
  return at32(b + 36) < 0x100000 && int64_t(at32(b + 36)) + 4 < file;
}

std::shared_ptr<ItLibrary> ItLibrary::open(std::shared_ptr<Source> source) {
  uint8_t h[44];
  if (!source || source->size() < 4096 || !source->read(0, h, sizeof h) || !itLibraryHead(h, sizeof h, source->size())) return nullptr;
  auto l = std::shared_ptr<ItLibrary>(new ItLibrary);
  // (The first song lies right behind the tables, the first sample's sound behind all the rest.)
  uint8_t w[4];
  const uint32_t sounds = at32(h + 4 * kSounds), last = at32(h + 4 * (kTables - 1));
  if (!source->read(sounds, w, 4)) return nullptr;
  const uint32_t top = at32(w);
  if (top <= last || int64_t(top) >= source->size() || top > (16u << 20)) return nullptr;
  l->head_.resize(top);
  if (!source->read(0, l->head_.data(), top)) return nullptr;
  const uint8_t* b = l->head_.data();
  const uint32_t first = at32(b + at32(h));
  if (first <= last || first > top) return nullptr;
  for (int t = 0; t < kTables; ++t) {
    const uint32_t from = at32(h + 4 * t), to = t + 1 < kTables ? at32(h + 4 * t + 4) : first;
    for (uint32_t at = from; at + 4 <= to; at += 4) l->tables_[t].push_back(at32(b + at));
    // (Offsets that only rise, each into the file.)
    const int64_t end = t == kSounds ? source->size() : top;
    for (size_t i = 0; i < l->tables_[t].size(); ++i) if (int64_t(l->tables_[t][i]) >= end || (i && l->tables_[t][i] <= l->tables_[t][i - 1])) return nullptr;
  }
  if (l->tables_[kSongs].size() > 1000 || l->tables_[kSounds].size() < 2) return nullptr;
  // Lengths in samples (then a sound takes half a byte, one or two for each) or in blocks of four bytes?
  int blocks = 0, single = 0;
  for (const uint32_t at : l->tables_[kSamples]) {
    if (at + 36 > top) return nullptr;
    const uint32_t which = at32(b + at), length = at32(b + at + 8);
    if (size_t(which) + 1 >= l->tables_[kSounds].size() || length < 16) continue;
    ++((l->tables_[kSounds][which + 1] - l->tables_[kSounds][which]) / length >= 3 ? blocks : single);
  }
  l->words_ = blocks > single;
  l->source_ = std::move(source);
  return l;
}

std::shared_ptr<ItSong> ItLibrary::song(size_t index) const {
  if (index >= songs()) return nullptr;
  const uint8_t* b = head_.data();
  const size_t top = head_.size();
  size_t p = tables_[kSongs][index];
  if (p + 12 > top) return nullptr;
  auto s = std::make_shared<ItSong>();
  s->global = std::min<int>(b[p], 128), s->tempo = std::max<int>(b[p + 1], 32), s->speed = std::max<int>(b[p + 2], 1);
  const size_t orders = b[p + 4], instruments = b[p + 5], samples = b[p + 6], patterns = b[p + 7], channels = b[p + 10];
  p += 12;
  if (!channels || channels > 64 || !orders || !patterns || p + channels * 2 + orders + (instruments + samples + patterns) * 2 > top) return nullptr;
  s->channels = int(channels);
  s->volume.assign(b + p, b + p + channels), p += channels;
  s->pan.assign(b + p, b + p + channels), p += channels;
  s->order.assign(b + p, b + p + orders), p += orders;
  auto list = [&](size_t n) {
    std::vector<int> out;
    for (size_t i = 0; i < n; ++i, p += 2) out.push_back(at16(b + p) == 0xFFFF ? -1 : at16(b + p));
    return out;
  };
  const std::vector<int> whichInstruments = list(instruments), whichSamples = list(samples), whichPatterns = list(patterns);

  auto envelope = [&](int which) {
    ItEnvelope e;
    if (which < 0 || size_t(which) >= tables_[kEnvelopes].size()) return e;
    const size_t at = tables_[kEnvelopes][size_t(which)];
    if (at + 12 > top) return e;
    const uint8_t* q = b + at;
    const size_t points = q[1], ticks = size_t(at16(q + 6)), levels = size_t(at16(q + 8));
    if (points < 1 || points > 25 || ticks >= tables_[kTicks].size() || levels >= tables_[kLevels].size()) return e;
    const size_t t = tables_[kTicks][ticks], v = tables_[kLevels][levels];
    if (t + points * 2 > top || v + points > top) return e;
    e.on = q[0] & 1, e.loops = q[0] & 2, e.holds = q[0] & 4;
    e.loopStart = q[2], e.loopEnd = q[3], e.holdStart = q[4], e.holdEnd = q[5];
    if (e.loopEnd >= int(points) || e.loopStart > e.loopEnd) e.loops = false;
    if (e.holdEnd >= int(points) || e.holdStart > e.holdEnd) e.holds = false;
    for (size_t i = 0; i < points; ++i) e.points.emplace_back(at16(b + t + i * 2), int8_t(b[v + i]));
    return e;
  };
  for (const int which : whichInstruments) {
    ItInstrument n;
    if (which >= 0 && size_t(which) < tables_[kInstruments].size() && tables_[kInstruments][size_t(which)] + 24 <= top) {
      const uint8_t* q = b + tables_[kInstruments][size_t(which)];
      n.next = q[0] & 3, n.check = q[1] & 3, n.action = q[2] & 3, n.fade = at16(q + 4), n.sway = int8_t(q[6]), n.middle = q[7], n.global = std::min<int>(q[8], 128);
      if (!(q[9] & 0x80)) n.pan = std::min<int>(q[9], 64);
      const size_t notes = size_t(at16(q + 12)), sounds = size_t(at16(q + 14));
      if (notes < tables_[kNotes].size() && sounds < tables_[kWhich].size() && tables_[kNotes][notes] + 120 <= top && tables_[kWhich][sounds] + 120 <= top) {
        std::memcpy(n.notes, b + tables_[kNotes][notes], 120), std::memcpy(n.samples, b + tables_[kWhich][sounds], 120);
      }
      n.volume = envelope(at16(q + 16)), n.place = envelope(at16(q + 18)), n.pitch = envelope(at16(q + 20));
    }
    s->instruments.push_back(std::move(n));
  }

  std::vector<uint8_t> raw;
  for (const int which : whichSamples) {
    ItSample m;
    if (which >= 0 && size_t(which) < tables_[kSamples].size()) {
      const uint8_t* q = b + tables_[kSamples][size_t(which)];
      const size_t sound = at32(q);
      const int kind = q[5];
      const bool packed = kind & 8, wide = kind & 2;
      const int64_t unit = words_ ? packed ? 8 : wide ? 2 : 4 : 1;
      const int64_t length = std::min<int64_t>(int64_t(at32(q + 8)) * unit, 64 << 20);
      m.global = std::min<int>(q[4], 64), m.volume = std::min<int>(q[6], 64), m.rate = std::clamp<double>(at32(q + 20), 100, 400000);
      m.vibratoSpeed = q[32], m.vibratoDepth = q[33], m.vibratoRate = q[34], m.vibratoShape = q[35] & 3;
      if (sound < tables_[kSounds].size() && length > 0) {
        const int64_t from = tables_[kSounds][sound], to = sound + 1 < tables_[kSounds].size() ? int64_t(tables_[kSounds][sound + 1]) : source_->size();
        const int64_t bytes = std::min(to - from, packed ? length / 2 + 5 : wide ? length * 2 : length);
        raw.resize(size_t(std::max<int64_t>(bytes, 0)));
        if (bytes > 0 && source_->read(from, raw.data(), raw.size())) {
          if (packed) unpack4(raw.data(), raw.size(), size_t(length), m.data);
          else if (wide) for (size_t i = 0; i + 1 < raw.size(); i += 2) m.data.push_back(float(int16_t(at16(raw.data() + i))) / 32768);
          else for (const uint8_t v : raw) m.data.push_back(float(int8_t(v)) / 128);
        }
      }
      const int64_t there = int64_t(m.data.size());
      auto loop = [&](int64_t from, int64_t to, bool back, int64_t& start, int64_t& end) {
        from *= unit, to = std::min(to * unit, there);
        if (from < 0 || to <= from + 1) return;
        start = from, end = to;
        // (There and back again: the way back written out behind it.)
        if (back) {
          if (int64_t(m.data.size()) > to) m.data.resize(size_t(to));
          for (int64_t i = to - 1; i >= from; --i) m.data.push_back(m.data[size_t(i)]);
          end = int64_t(m.data.size());
        }
      };
      if (kind & 16) loop(at32(q + 12), at32(q + 16), kind & 64, m.loopStart, m.loopEnd);
      if (kind & 32) loop(at32(q + 24), at32(q + 28), false, m.holdStart, m.holdEnd);
    }
    s->samples.push_back(std::move(m));
  }

  for (const int which : whichPatterns) {
    ItPattern t;
    if (which >= 0 && size_t(which) < tables_[kPatterns].size()) {
      const size_t from = tables_[kPatterns][size_t(which)];
      if (from + 5 > top) return nullptr;
      size_t q = from + 5;
      const size_t end = std::min(top, from + 5 + size_t(at16(b + from)));
      t.rows = b[from + 4] + 1;
      t.cells.resize(size_t(t.rows) * channels);
      // Each entry: its two highest bits say what comes (1 a volume; 2 a note and an instrument; 3 a byte that tells), the others the channel.
      for (int row = 0; row < t.rows && q < end; ++row) {
        while (q < end && b[q]) {
          const int head = b[q++], kind = head >> 6;
          ItCell c;
          auto take = [&]() -> int { return q < end ? b[q++] : 0; };
          if (kind == 1) c.volume = uint8_t(take());
          else if (kind == 2) {
            const int note = take();
            c.note = uint8_t(note & 0x7F), c.instrument = uint8_t(take());
            if (note & 0x80) c.volume = uint8_t(take());
          } else if (kind == 3) {
            const int has = take();
            c.effect = uint8_t(has & 31), c.value = has & 31 ? uint8_t(take()) : 0;
            if (has & 32) c.note = uint8_t(take());
            if (has & 64) c.instrument = uint8_t(take());
            if (has & 128) c.volume = uint8_t(take());
          }
          if (size_t(head & 63) < channels) t.cells[size_t(row) * channels + size_t(head & 63)] = c;
        }
        ++q;
      }
    }
    s->patterns.push_back(std::move(t));
  }
  return s;
}

} // namespace gamemusic
