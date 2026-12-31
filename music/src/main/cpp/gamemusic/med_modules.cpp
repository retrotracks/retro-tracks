// OctaMED's songs (MMD0 and MMD1), as many Amiga games have them: blocks of any length, sounds of the sampled and of the
// synthesized kind. They become a Module like the others; what is their own is played by dos_modules.cpp when `med` is set.
#include <algorithm>
#include <cmath>
#include <cstring>

#include "dos_songs.h"

namespace gamemusic {
namespace {

struct Reader {
  const uint8_t* b;
  size_t size;
  uint32_t four(size_t at) const { return at + 4 <= size ? uint32_t(b[at]) << 24 | uint32_t(b[at + 1]) << 16 | uint32_t(b[at + 2]) << 8 | b[at + 3] : 0; }
  uint32_t two(size_t at) const { return at + 2 <= size ? uint32_t(b[at]) << 8 | b[at + 1] : 0; }
  int one(size_t at) const { return at < size ? b[at] : 0; }
};

// (Samples and waves of eight bits, or of sixteen.)
void eightBits(const Reader& r, size_t from, size_t length, bool wide, ModuleSample& q) {
  if (from >= r.size) return;
  length = std::min(length, r.size - from);
  if (wide) {
    q.data.resize(length / 2);
    for (size_t k = 0; k < q.data.size(); ++k) q.data[k] = float(int16_t(r.two(from + k * 2))) / 32768.0f;
  } else {
    q.data.resize(length);
    for (size_t k = 0; k < length; ++k) q.data[k] = float(int8_t(r.b[from + k])) / 128.0f;
  }
}

} // namespace

size_t medSize(const uint8_t* b, size_t size) {
  if (size < 52 + 788 || std::memcmp(b, "MMD", 3) != 0 || (b[3] != '0' && b[3] != '1')) return 0;
  const Reader r{b, size};
  const size_t whole = r.four(4), song = r.four(8), blocks = r.four(16), samples = r.four(24);
  if (whole < 840 || whole > size + 4096 || song < 52 || song + 788 > size || blocks < 52 || blocks >= size || samples >= size) return 0;
  const size_t count = r.two(song + 504), length = r.two(song + 506);
  if (!count || count > 1000 || !length || length > 256 || r.one(song + 787) > 63 || blocks + count * 4 > size) return 0;
  for (size_t i = 0; i < count; ++i) if (const size_t at = r.four(blocks + i * 4); at < 52 || at + 8 > size) return 0;
  return std::min(whole, size);
}

std::shared_ptr<Module> medModule(const uint8_t* b, size_t size) {
  if (!medSize(b, size)) return nullptr;
  const Reader r{b, size};
  auto m = std::make_shared<Module>();
  const size_t song = r.four(8), blocks = r.four(16), heads = r.four(24), more = r.four(32), count = r.two(song + 504);
  const bool later = b[3] == '1';
  const int flags = r.one(song + 767), flags2 = r.one(song + 768), kinds = r.one(song + 787);
  m->kind = "MED", m->amiga = true, m->med = true, m->everyTick = !(flags & 0x20);
  m->speed = std::clamp(r.one(song + 769), 1, 32);
  m->global = std::clamp(r.one(song + 786), 1, 64);
  // How fast: the timer's own number, or beats a minute.
  static const int old[10] = {195, 97, 65, 49, 39, 32, 28, 24, 22, 20}, eight[10] = {179, 164, 152, 141, 131, 123, 116, 110, 104, 99};
  const int tempo = std::max(1, int(r.two(song + 764)));
  m->ticksOf = [flags, flags2](int t) {
    if (flags2 & 0x20) return double(t) * ((flags2 & 0x1F) + 1) / 4.0;
    if (flags & 0x40) return double(eight[std::clamp(t, 1, 10) - 1]);
    return t <= 10 ? double(old[std::max(t, 1) - 1]) : t * 709379.0 / 470000.0 * 2.5;
  };
  m->tempo = std::max(8.0, m->ticksOf(tempo));
  // Its title.
  if (more && more + 52 <= size) if (const size_t at = r.four(more + 44), n = r.four(more + 48); at && n < 200 && at + n <= size) for (size_t i = 0; i < n && b[at + i]; ++i) m->title += b[at + i] >= 32 && b[at + i] < 127 ? char(b[at + i]) : ' ';
  // Its sounds. One with several octaves becomes several: octave[i][k] is the k-th octave's, and how far that is moved.
  struct Octave { int sample = 0, move = 0; };
  std::vector<std::vector<Octave>> octaves(64);
  const size_t extra = more ? r.four(more + 4) : 0, extras = more ? r.two(more + 8) : 0, extraSize = more ? r.two(more + 10) : 0;
  m->samples.resize(size_t(kinds) + 1);
  std::vector<int> moved(64);
  for (int i = 1; i <= kinds; ++i) {
    ModuleSample q;
    const size_t info = song + size_t(i - 1) * 8, at = r.four(heads + size_t(i - 1) * 4);
    const int64_t from = int64_t(r.two(info)) * 2, span = int64_t(r.two(info + 2)) * 2;
    q.volume = std::min(r.one(info + 6), 64), moved[size_t(i)] = int8_t(r.one(info + 7));
    if (extra && size_t(i) <= extras && extraSize >= 2) {
      const size_t x = extra + size_t(i - 1) * extraSize;
      q.hold = r.one(x), q.decay = r.one(x + 1);
      if (extraSize >= 4) q.middle = 8363 * std::pow(2.0, int8_t(r.one(x + 3)) / 96.0);
    }
    if (at >= 52 && at + 6 < size) {
      const size_t length = r.four(at);
      const int type = int16_t(r.two(at + 4));
      const auto round = [](ModuleSample& s, int64_t a, int64_t n) { if (n > 2 && a < int64_t(s.data.size())) s.loopStart = a, s.loopEnd = std::min<int64_t>(a + n, int64_t(s.data.size())); };
      if (type == -1 || type == -2) {
        auto y = std::make_shared<ModuleSynth>();
        q.decay = r.one(at + 6);
        const size_t v = std::min<size_t>(r.two(at + 14), 128), w = std::min<size_t>(r.two(at + 16), 128), waves = std::min<size_t>(r.two(at + 20), 64);
        for (size_t k = 0; k < v; ++k) y->volume.push_back(uint8_t(r.one(at + 22 + k)));
        for (size_t k = 0; k < w; ++k) y->wave.push_back(uint8_t(r.one(at + 150 + k)));
        y->volumeSpeed = std::max(1, r.one(at + 18)), y->waveSpeed = std::max(1, r.one(at + 19));
        for (size_t k = 0; k < waves; ++k) {
          ModuleSample wave;
          const size_t p = at + r.four(at + 278 + k * 4);
          if (type == -2 && k == 0) {
            eightBits(r, p + 6, r.four(p), false, wave);
            round(wave, int64_t(r.two(at + 10)) * 2, int64_t(r.two(at + 12)) * 2);
            if (!wave.loopEnd) round(wave, from, span);
          } else {
            eightBits(r, p + 2, size_t(r.two(p)) * 2, false, wave);
            wave.loopStart = 0, wave.loopEnd = int64_t(wave.data.size());
          }
          y->waves.push_back(std::move(wave));
        }
        if (!y->waves.empty()) q.synth = std::move(y);
      } else if (type >= 0 && (type & 15) <= 2 && (type & 15) >= 1 && length >= 62) {
        // (Five octaves or three: the highest first, each below it twice as long.)
        const int parts = (type & 15) == 1 ? 5 : 3;
        const size_t base = length / ((size_t(1) << parts) - 1);
        for (int k = 0; k < parts; ++k) {
          ModuleSample s = q;
          const size_t n = base << (parts - 1 - k), before = base * ((size_t(1) << (parts - 1 - k)) - 1);
          eightBits(r, at + 6 + before, n, false, s);
          round(s, from << (parts - 1 - k), span << (parts - 1 - k));
          octaves[size_t(i)].push_back({int(m->samples.size()), 0});
          m->samples.push_back(std::move(s));
        }
      } else if (type >= 0) {
        eightBits(r, at + 6, length, type & 16, q);
        round(q, type & 16 ? from / 2 : from, type & 16 ? span / 2 : span);
      }
    }
    m->samples[size_t(i)] = std::move(q);
  }
  if (m->samples.size() > 250) return nullptr;
  // Its blocks.
  const int up = int8_t(r.one(song + 766));
  int most = 1;
  for (size_t i = 0; i < count; ++i) { const size_t at = r.four(blocks + i * 4); most = std::max(most, later ? int(r.two(at)) : r.one(at)); }
  if (most > 64) return nullptr;
  m->channels = most;
  for (int k = 0; k < most; ++k) {
    m->pan.push_back((k & 3) == 0 || (k & 3) == 3 ? 0.3f : 0.7f);
    m->loud.push_back(k < 16 ? float(std::min(r.one(song + 770 + size_t(k)), 64)) / 64.0f : 1.0f);
  }
  if (std::all_of(m->loud.begin(), m->loud.end(), [](float v) { return v <= 0; })) std::fill(m->loud.begin(), m->loud.end(), 1.0f);
  for (size_t i = 0; i < count; ++i) {
    size_t at = r.four(blocks + i * 4);
    const int tracks = later ? int(r.two(at)) : r.one(at), lines = (later ? int(r.two(at + 2)) : r.one(at + 1)) + 1;
    at += later ? 8 : 2;
    if (lines > 3200) return nullptr;
    std::vector<ModuleCell> cells(size_t(lines) * size_t(most));
    std::vector<int> last(size_t(most), 0);
    for (int l = 0; l < lines; ++l) for (int t = 0; t < tracks; ++t, at += later ? 4 : 3) {
      ModuleCell& c = cells[size_t(l) * size_t(most) + size_t(t)];
      int note, which;
      if (later) note = r.one(at) & 0x7F, which = r.one(at + 1) & 0x3F, c.effect = uint8_t(r.one(at + 2)), c.value = uint8_t(r.one(at + 3));
      else note = r.one(at) & 0x3F, which = r.one(at + 1) >> 4 | (r.one(at) & 0x80 ? 0x10 : 0) | (r.one(at) & 0x40 ? 0x20 : 0), c.effect = r.one(at + 1) & 15, c.value = uint8_t(r.one(at + 2));
      if (which > kinds) which = 0;
      if (which) last[size_t(t)] = which;
      c.instrument = uint8_t(which);
      if (note) {
        const int kind = last[size_t(t)];
        note += up + moved[size_t(kind)];
        if (const auto& o = octaves[size_t(kind)]; !o.empty()) {
          // (Which of its octaves, and where in it.)
          static const int five[6][2] = {{0, 12}, {1, 12}, {2, 12}, {3, 12}, {3, 24}, {4, 24}}, three[6][2] = {{0, 0}, {0, 12}, {1, 12}, {1, 24}, {2, 24}, {2, 36}};
          const int octave = std::clamp((note - 1) / 12, 0, 5), *how = o.size() == 5 ? five[octave] : three[octave];
          c.instrument = uint8_t(o[size_t(how[0])].sample);
          note = (note - 1 + 1200) % 12 + 1 + how[1];
        }
        c.note = uint8_t(std::clamp(note + 12, 1, 108));
      }
      // Loudness in tens, unless they are said to be plain numbers.
      if (c.effect == 12 && !(flags & 0x10)) c.value = uint8_t(std::min(64, (c.value >> 4 & 7) * 10 + (c.value & 15)));
    }
    m->patterns.push_back(std::move(cells));
  }
  for (size_t i = 0, n = r.two(song + 506); i < n; ++i) m->order.push_back(r.one(song + 508 + i));
  return m;
}

} // namespace gamemusic
