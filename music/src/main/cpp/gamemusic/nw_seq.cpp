#include "nw_seq.h"
#include "sequence_seek.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <map>
#include <set>

namespace gamemusic {

namespace {

struct Bytes {
  std::vector<uint8_t> d;
  bool big = false;
  bool has(size_t at, size_t n) const { return at + n <= d.size() && at + n >= at; }
  uint8_t u8(size_t at) const { return at < d.size() ? d[at] : 0; }
  uint16_t u16(size_t at) const { return !has(at, 2) ? 0 : big ? uint16_t(d[at] << 8 | d[at + 1]) : uint16_t(d[at + 1] << 8 | d[at]); }
  uint32_t u32(size_t at) const { return !has(at, 4) ? 0 : big ? uint32_t(u16(at)) << 16 | u16(at + 2) : uint32_t(u16(at + 2)) << 16 | u16(at); }
  int32_t s32(size_t at) const { return int32_t(u32(at)); }
  float f32(size_t at) const { const uint32_t v = u32(at); float f; std::memcpy(&f, &v, 4); return f; }
  bool is(size_t at, const char* tag) const { return has(at, 4) && std::memcmp(d.data() + at, tag, 4) == 0; }
  std::string text(size_t at, size_t most = 260) const {
    std::string s;
    while (at < d.size() && d[at] && s.size() < most) s += char(d[at++]);
    return s;
  }
};

bool take(Source& file, int64_t at, int64_t size, std::vector<uint8_t>& out) {
  if (at < 0 || size <= 0 || size > (64 << 20) || at + size > file.size()) return false;
  out.resize(size_t(size));
  return file.read(at, out.data(), out.size());
}

// Where a file lies: in the archive itself or in one next to it.
struct Place { std::shared_ptr<Source> in; int64_t at = -1, size = 0; int64_t waves = -1, wavesSize = 0; };

} // namespace

struct NwWave {
  bool good = false, decoded = false, loops = false;
  int channels = 1, coding = 0;
  double rate = 32000;
  uint32_t frames = 0, loopStart = 0;
  std::shared_ptr<Source> in;
  int64_t data[2] = {-1, -1};
  int16_t coef[2][16] = {}, before[2][2] = {};
  std::vector<int16_t> pcm[2];
};

// What an instrument says for one key and loudness.
struct NwRegion {
  uint32_t archive = 0, wave = 0;  // a wave archive and a place in it
  int key = 60, volume = 127, pan = 64;
  int attack = 127, decay = 127, sustain = 127, hold = 0, release = 127;
  double pitch = 1;
  bool ignoreOff = false;
};

class NwArchive {
public:
  virtual ~NwArchive() = default;
  virtual std::vector<NwSequence> sequences() = 0;
  virtual bool sequence(int index, Bytes& notes, uint32_t& begin, uint32_t& start, std::array<int, 4>& banks, int& volume) = 0;
  virtual bool region(int bank, int program, int key, int velocity, NwRegion& out) = 0;
  const NwWave* wave(const NwRegion& r, bool sound) {
    NwWave& w = waves_[{r.archive, r.wave}];
    if (!w.in) { w.in = file_, w.good = describe(r, w); }
    if (w.good && sound && !w.decoded) decode(w);
    return w.good ? &w : nullptr;
  }

protected:
  virtual bool describe(const NwRegion& r, NwWave& w) = 0;
  static void decode(NwWave& w);
  std::shared_ptr<Source> file_;
  NwBeside beside_;
  std::map<std::pair<uint32_t, uint32_t>, NwWave> waves_;
};

void NwArchive::decode(NwWave& w) {
  w.decoded = true;
  for (int c = 0; c < w.channels; ++c) {
    std::vector<uint8_t> raw;
    const int64_t size = w.coding == 0 ? w.frames : w.coding != 2 ? int64_t(w.frames) * 2 : int64_t(w.frames + 13) / 14 * 8;
    const int64_t there = std::min<int64_t>(size, w.in->size() - w.data[c]);
    if (!take(*w.in, w.data[c], there, raw)) { w.good = false; return; }
    std::vector<int16_t>& out = w.pcm[c];
    out.reserve(w.frames);
    const bool big = w.coding == 3;  // (16 bits, the high half first)
    if (w.coding == 0) for (const uint8_t b : raw) out.push_back(int16_t(int8_t(b) * 256));
    else if (w.coding != 2) for (size_t i = 0; i + 1 < raw.size(); i += 2) out.push_back(big ? int16_t(raw[i] << 8 | raw[i + 1]) : int16_t(raw[i + 1] << 8 | raw[i]));
    else {
      int one = w.before[c][0], two = w.before[c][1];
      for (size_t at = 0; at + 1 < raw.size() && out.size() < w.frames; at += 8) {
        const int scale = 1 << (raw[at] & 15), which = raw[at] >> 4 & 7, a = w.coef[c][which * 2], b = w.coef[c][which * 2 + 1];
        for (size_t i = 0; i < 14 && out.size() < w.frames; ++i) {
          const size_t p = at + 1 + i / 2;
          if (p >= raw.size()) break;
          int n = i & 1 ? raw[p] & 15 : raw[p] >> 4;
          if (n > 7) n -= 16;
          const int v = std::clamp((n * scale * 2048 + 1024 + a * one + b * two) >> 11, -32768, 32767);
          out.push_back(int16_t(v)), two = one, one = v;
        }
      }
    }
    if (out.empty()) { w.good = false; return; }
  }
  w.frames = uint32_t(w.channels > 1 ? std::min(w.pcm[0].size(), w.pcm[1].size()) : w.pcm[0].size());
  if (w.loopStart >= w.frames) w.loops = false;
}

namespace {

// --- BCSAR and BFSAR ------------------------------------------------------------------------------------------------

struct Ref { uint16_t type = 0; int32_t offset = -1; explicit operator bool() const { return offset != -1 && offset != 0; } };
Ref refAt(const Bytes& b, size_t at) { return {b.u16(at), b.has(at, 8) ? b.s32(at + 4) : -1}; }

// The blocks of one of these files, by their kind: where each begins.
std::map<uint16_t, std::pair<uint32_t, uint32_t>> blocksOf(const Bytes& b, size_t at = 0) {
  std::map<uint16_t, std::pair<uint32_t, uint32_t>> blocks;
  const uint32_t n = b.u16(at + 16);
  for (uint32_t i = 0; i < n && i < 8; ++i) blocks[b.u16(at + 20 + i * 12)] = {b.u32(at + 24 + i * 12), b.u32(at + 28 + i * 12)};
  return blocks;
}

class CafeArchive : public NwArchive {
public:
  bool open(std::shared_ptr<Source> file, NwBeside beside) {
    file_ = std::move(file), beside_ = std::move(beside);
    Bytes head;
    if (!take(*file_, 0, std::min<int64_t>(file_->size(), 0x60), head.d) || head.d.size() < 0x38) return false;
    head.big = big_ = head.d[4] == 0xFE;
    auto blocks = blocksOf(head);
    if (!blocks.count(0x2001) || !blocks.count(0x2002)) return false;
    if (!take(*file_, blocks[0x2001].first, blocks[0x2001].second, info_.d)) return false;
    info_.big = big_;
    files_ = int64_t(blocks[0x2002].first) + 8;
    for (uint32_t i = 0; i < 8; ++i) {
      const Ref r = refAt(info_, 8 + i * 8);
      if (r) tables_[r.type] = 8 + uint32_t(r.offset);
    }
    if (blocks.count(0x2000)) {
      Bytes s;
      s.big = big_;
      if (take(*file_, blocks[0x2000].first, blocks[0x2000].second, s.d)) {
        const Ref table = refAt(s, 8);
        const uint32_t base = 8 + uint32_t(table.offset), n = table ? std::min<uint32_t>(s.u32(base), 200000) : 0;
        for (uint32_t i = 0; i < n; ++i) names_.push_back(s.text(base + s.u32(base + 4 + i * 12 + 4)));
      }
    }
    return tables_.count(0x2100) && tables_.count(0x2106);
  }

  std::vector<NwSequence> sequences() override {
    std::vector<NwSequence> list;
    std::map<uint32_t, int> uses;
    const uint32_t n = count(0x2100);
    for (uint32_t i = 0; i < n; ++i) {
      const uint32_t s = entry(0x2100, i);
      const Ref more = refAt(info_, s + 12);
      if (!s || more.type != 0x2203 || !more) continue;
      NwSequence q;
      q.index = int(i), q.file = info_.u32(s);
      const uint32_t d = s + uint32_t(more.offset);
      q.start = info_.u32(d + 12) & 1 ? info_.u32(d + 16) : 0;
      const Ref banks = refAt(info_, d);
      if (banks && info_.u32(d + uint32_t(banks.offset))) q.bank = int(info_.u32(d + uint32_t(banks.offset) + 4) & 0xFFFFFF);
      // (Which of the sounds' own things are there: the first, bit 0, is its name.)
      const uint32_t name = info_.u32(s + 20) & 1 ? info_.u32(s + 24) : ~0u;
      if (name < names_.size()) q.name = names_[name];
      ++uses[q.file];
      list.push_back(std::move(q));
    }
    for (NwSequence& q : list) q.shared = uses[q.file] > 3;
    return list;
  }

  bool sequence(int index, Bytes& notes, uint32_t& begin, uint32_t& start, std::array<int, 4>& banks, int& volume) override {
    const uint32_t s = entry(0x2100, uint32_t(index));
    if (!s) return false;
    const Ref more = refAt(info_, s + 12);
    if (more.type != 0x2203 || !more) return false;
    const uint32_t d = s + uint32_t(more.offset);
    volume = info_.u8(s + 8);
    start = info_.u32(d + 12) & 1 ? info_.u32(d + 16) : 0;
    banks.fill(-1);
    if (const Ref b = refAt(info_, d)) {
      const uint32_t t = d + uint32_t(b.offset), n = info_.u32(t);
      for (uint32_t i = 0; i < n && i < 4; ++i) if (const uint32_t v = info_.u32(t + 4 + i * 4); v != 0xFFFFFFFFu) banks[i] = int(v & 0xFFFFFF);
    }
    const Place p = place(info_.u32(s));
    notes.big = big_;
    if (!p.in || p.size > (8 << 20) || !take(*p.in, p.at, p.size, notes.d)) return false;
    auto blocks = blocksOf(notes);
    if (!blocks.count(0x5000)) return false;
    begin = blocks[0x5000].first + 8;
    return begin + start < notes.d.size();
  }

  bool region(int bank, int program, int key, int velocity, NwRegion& out) override {
    const Bytes* b = bankOf(bank);
    if (!b) return false;
    auto blocks = blocksOf(*b);
    if (!blocks.count(0x5800)) return false;
    const uint32_t info = blocks[0x5800].first + 8;
    const Ref waves = refAt(*b, info), list = refAt(*b, info + 8);
    if (!waves || !list) return false;
    const uint32_t instruments = info + uint32_t(list.offset);
    if (program < 0 || uint32_t(program) >= b->u32(instruments)) return false;
    const Ref one = refAt(*b, instruments + 4 + uint32_t(program) * 8);
    if (!one) return false;
    uint32_t at = instruments + uint32_t(one.offset);
    for (const int value : {key, velocity}) {
      const Ref kind = refAt(*b, at);
      if (!kind) return false;
      at += uint32_t(kind.offset);
      Ref next;
      if (kind.type == 0x6000) next = refAt(*b, at);
      else if (kind.type == 0x6001) {
        const uint32_t n = b->u32(at);
        if (n > 128) return false;
        uint32_t i = 0;
        while (i < n && value > b->u8(at + 4 + i)) ++i;
        if (i >= n) return false;
        next = refAt(*b, at + 4 + ((n + 3) & ~3u) + i * 8);
      } else if (kind.type == 0x6002) {
        const int low = b->u8(at), high = b->u8(at + 1);
        if (value < low || value > high) return false;
        next = refAt(*b, at + 4 + uint32_t(value - low) * 8);
      }
      if (!next) return false;
      at += uint32_t(next.offset);
    }
    const uint32_t table = info + uint32_t(waves.offset), which = b->u32(at), flags = b->u32(at + 4);
    if (which >= b->u32(table)) return false;
    out.archive = b->u32(table + 4 + which * 8) & 0xFFFFFF, out.wave = b->u32(table + 8 + which * 8);
    // What is there, one after the other, as the bits say.
    uint32_t f = at + 8;
    for (int bit = 0; bit < 32; ++bit) {
      if (!(flags >> bit & 1)) continue;
      const uint32_t v = b->u32(f);
      if (bit == 0) out.key = int(v & 127);
      else if (bit == 1) out.volume = int(v & 255);
      else if (bit == 2) out.pan = int(v & 255);
      else if (bit == 3) out.pitch = b->f32(f);
      else if (bit == 4) out.ignoreOff = v & 255;
      else if (bit == 9 && v) {
        const uint32_t e = at + v;
        if (const Ref curve = refAt(*b, e)) {
          const uint32_t c = e + uint32_t(curve.offset);
          out.attack = b->u8(c), out.decay = b->u8(c + 1), out.sustain = b->u8(c + 2), out.hold = b->u8(c + 3), out.release = b->u8(c + 4);
        }
      }
      f += 4;
    }
    if (!(out.pitch > 0.01 && out.pitch < 100)) out.pitch = 1;
    return true;
  }

protected:
  bool describe(const NwRegion& r, NwWave& w) override {
    const uint32_t a = entry(0x2103, r.archive);
    if (!a) return false;
    const Place p = place(info_.u32(a));
    if (!p.in) return false;
    // The list of the waves in that archive.
    auto found = lists_.find(r.archive);
    if (found == lists_.end()) {
      Bytes head, list;
      uint32_t base = 0;
      head.big = list.big = big_;
      if (take(*p.in, p.at, std::min<int64_t>(p.size, 0x40), head.d)) {
        auto blocks = blocksOf(head);
        if (blocks.count(0x6800) && blocks.count(0x6801) && take(*p.in, p.at + blocks[0x6800].first, blocks[0x6800].second, list.d)) base = blocks[0x6801].first + 8;
      }
      found = lists_.emplace(r.archive, std::make_pair(std::move(list), base)).first;
    }
    const Bytes& list = found->second.first;
    if (!found->second.second || r.wave >= list.u32(8)) return false;
    const int64_t offset = list.s32(12 + size_t(r.wave) * 12 + 4);
    if (offset < 0) return false;
    const int64_t file = p.at + found->second.second + offset;
    Bytes h;
    h.big = big_;
    if (!take(*p.in, file, std::min<int64_t>(0x400, p.in->size() - file), h.d) || h.d.size() < 0x40) return false;
    h.big = h.d[4] == 0xFE;
    auto blocks = blocksOf(h);
    if (!blocks.count(0x7000) || !blocks.count(0x7001)) return false;
    const uint32_t info = blocks[0x7000].first + 8, data = blocks[0x7001].first + 8;
    w.in = p.in, w.coding = h.u8(info), w.loops = h.u8(info + 1) != 0, w.rate = h.u32(info + 4), w.loopStart = h.u32(info + 8), w.frames = h.u32(info + 12);
    const uint32_t channels = info + 20, n = h.u32(channels);
    if (!n || n > 8 || w.coding > 2 || w.frames == 0 || w.frames > (64u << 20) || w.rate < 1000 || w.rate > 200000) return false;
    w.channels = n > 1 ? 2 : 1;
    if (w.coding == 1 && h.big) w.coding = 3;
    for (int c = 0; c < w.channels; ++c) {
      const Ref one = refAt(h, channels + 4 + uint32_t(c) * 8);
      if (!one) return false;
      const uint32_t at = channels + uint32_t(one.offset);
      const Ref sound = refAt(h, at), dsp = refAt(h, at + 8);
      w.data[c] = file + data + std::max(0, sound.offset);
      if (w.coding == 2) {
        if (!dsp || !h.has(at + uint32_t(dsp.offset), 38)) return false;
        for (uint32_t i = 0; i < 16; ++i) w.coef[c][i] = int16_t(h.u16(at + uint32_t(dsp.offset) + i * 2));
        w.before[c][0] = int16_t(h.u16(at + uint32_t(dsp.offset) + 34)), w.before[c][1] = int16_t(h.u16(at + uint32_t(dsp.offset) + 36));
      }
    }
    return true;
  }

private:
  uint32_t count(uint16_t table) const { const auto t = tables_.find(table); return t == tables_.end() ? 0 : std::min<uint32_t>(info_.u32(t->second), 200000); }
  uint32_t entry(uint16_t table, uint32_t i) const {
    if (i >= count(table)) return 0;
    const uint32_t base = tables_.at(table);
    const Ref r = refAt(info_, base + 4 + size_t(i) * 8);
    return r ? base + uint32_t(r.offset) : 0;
  }
  const Bytes* bankOf(int bank) {
    auto it = banks_.find(bank);
    if (it == banks_.end()) {
      Bytes b;
      b.big = big_;
      if (const uint32_t e = bank >= 0 ? entry(0x2101, uint32_t(bank)) : 0) {
        const Place p = place(info_.u32(e));
        if (!p.in || p.size > (8 << 20) || !take(*p.in, p.at, p.size, b.d)) b.d.clear();
      }
      it = banks_.emplace(bank, std::move(b)).first;
    }
    return it->second.d.empty() ? nullptr : &it->second;
  }
  Place place(uint32_t file) {
    const uint32_t f = entry(0x2106, file);
    if (!f) return {};
    const Ref r = refAt(info_, f);
    if (r.type == 0x220C && r) {
      const uint32_t at = f + uint32_t(r.offset);
      const int32_t offset = info_.s32(at + 4);
      if (offset != -1 && info_.u32(at + 8)) return {file_, files_ + offset, info_.u32(at + 8)};
    }
    // Not by itself: it lies in one of the groups.
    if (!grouped_) {
      grouped_ = true;
      for (uint32_t i = 0; i < count(0x2105); ++i) {
        const uint32_t g = entry(0x2105, i);
        if (!g || info_.u32(g) == file) continue;
        const uint32_t e = entry(0x2106, info_.u32(g));
        if (!e) continue;
        const Ref k = refAt(info_, e);
        Place p;
        if (k.type == 0x220C && k) {
          const uint32_t at = e + uint32_t(k.offset);
          if (info_.s32(at + 4) != -1) p = {file_, files_ + info_.s32(at + 4), info_.u32(at + 8)};
        } else if (k.type == 0x220D && k && beside_) {
          if (auto other = beside_(info_.text(e + uint32_t(k.offset)))) p = {other, 0, other->size()};
        }
        Bytes head, list;
        head.big = list.big = big_;
        if (!p.in || !take(*p.in, p.at, std::min<int64_t>(p.size, 0x60), head.d)) continue;
        auto blocks = blocksOf(head);
        if (!blocks.count(0x7800) || !blocks.count(0x7801) || !take(*p.in, p.at + blocks[0x7800].first, blocks[0x7800].second, list.d)) continue;
        const int64_t base = p.at + blocks[0x7801].first + 8;
        const uint32_t n = std::min<uint32_t>(list.u32(8), 100000);
        for (uint32_t j = 0; j < n; ++j) {
          const Ref one = refAt(list, 12 + size_t(j) * 8);
          if (!one) continue;
          const size_t at = 8 + size_t(one.offset);
          if (list.s32(at + 8) != -1 && list.u32(at + 12)) inGroups_.emplace(list.u32(at), Place{p.in, base + list.s32(at + 8), int64_t(list.u32(at + 12))});
        }
      }
    }
    const auto it = inGroups_.find(file);
    return it == inGroups_.end() ? Place{} : it->second;
  }

  bool big_ = false, grouped_ = false;
  Bytes info_;
  int64_t files_ = 0;
  std::map<uint16_t, uint32_t> tables_;
  std::vector<std::string> names_;
  std::map<int, Bytes> banks_;
  std::map<uint32_t, std::pair<Bytes, uint32_t>> lists_;
  std::map<uint32_t, Place> inGroups_;
};

// --- BRSAR, the Wii's -------------------------------------------------------------------------------------------------
// The same in an older shape, high half first: an INFO block of tables (references of 8 bytes: a byte saying it is an
// offset, a byte of kind, two spare, the offset from the block's data), the files in groups, each with the waves of its
// banks beside it (RWAR, a list of RWAV files); sequences (RSEQ) whose notes are the 3DS's; banks (RBNK) whose
// instruments split by key and loudness down to one wave.

class RevoArchive : public NwArchive {
public:
  bool open(std::shared_ptr<Source> file, NwBeside beside) {
    file_ = std::move(file), beside_ = std::move(beside);
    Bytes head;
    head.big = true;
    if (!take(*file_, 0, 0x28, head.d) || !head.is(0, "RSAR")) return false;
    info_.big = true;
    if (!take(*file_, head.u32(0x18), head.u32(0x1C), info_.d) || !info_.is(0, "INFO")) return false;
    for (int k = 0; k < 5; ++k) tables_[k] = 8 + info_.u32(8 + uint32_t(k) * 8 + 4);
    // The groups: where each file lies, and the waves beside it.
    for (uint32_t i = 0; i < count(4); ++i) {
      const uint32_t g = entry(4, i);
      if (!g) continue;
      const int64_t at = info_.u32(g + 16), waves = info_.u32(g + 24);
      const uint32_t items = 8 + info_.u32(g + 36), n = std::min<uint32_t>(info_.u32(items), 100000);
      for (uint32_t j = 0; j < n; ++j) {
        const uint32_t e = 8 + info_.u32(items + 4 + j * 8 + 4);
        if (!info_.has(e, 20)) continue;
        Place p{file_, at + info_.u32(e + 4), int64_t(info_.u32(e + 8)), waves + info_.u32(e + 12), int64_t(info_.u32(e + 16))};
        if (p.size > 0 && p.at + p.size <= file_->size()) files_.emplace(info_.u32(e), p);
      }
    }
    // The names.
    Bytes s;
    s.big = true;
    if (take(*file_, head.u32(0x10), head.u32(0x14), s.d) && s.is(0, "SYMB")) {
      const uint32_t list = 8 + s.u32(8), n = std::min<uint32_t>(s.u32(list), 200000);
      for (uint32_t i = 0; i < n; ++i) names_.push_back(s.text(8 + s.u32(list + 4 + i * 4)));
    }
    return count(0) > 0 && !files_.empty();
  }

  std::vector<NwSequence> sequences() override {
    std::vector<NwSequence> list;
    std::map<uint32_t, int> uses;
    for (uint32_t i = 0; i < count(0); ++i) {
      const uint32_t s = entry(0, i);
      const int kind = s && info_.has(s, 0x2C) ? info_.u8(s + 0x16) : 0;  // (1 a sequence, 3 a wave of its own)
      if (kind != 1 && kind != 3) continue;
      const uint32_t more = 8 + info_.u32(s + 0x1C);
      NwSequence q;
      q.index = int(i), q.file = info_.u32(s + 4), q.start = info_.u32(more), q.bank = kind == 1 ? int(info_.u32(more + 4)) : -1;
      if (const uint32_t name = info_.u32(s); name < names_.size()) q.name = names_[name];
      ++uses[q.file];
      list.push_back(std::move(q));
    }
    for (NwSequence& q : list) q.shared = uses[q.file] > 3;
    return list;
  }

  bool sequence(int index, Bytes& notes, uint32_t& begin, uint32_t& start, std::array<int, 4>& banks, int& volume) override {
    const uint32_t s = entry(0, uint32_t(index));
    if (!s || (info_.u8(s + 0x16) != 1 && info_.u8(s + 0x16) != 3)) return false;
    const uint32_t more = 8 + info_.u32(s + 0x1C);
    volume = info_.u8(s + 0x14), start = info_.u32(more);
    banks.fill(-1);
    if (info_.u8(s + 0x16) == 3) {
      // A wave by itself: played as one note held at the wave's own key until it ends (or for ever, if it goes round).
      NwRegion r;
      if (!waveSound(index, r)) return false;
      notes.big = true, notes.d = {uint8_t(r.key), 127, 0, 0xFF};
      begin = start = 0, banks[0] = -2 - index;
      return true;
    }
    banks[0] = int(info_.u32(more + 4));
    const auto f = files_.find(info_.u32(s + 4));
    notes.big = true;
    if (f == files_.end() || f->second.size > (8 << 20) || !take(*file_, f->second.at, f->second.size, notes.d) || !notes.is(0, "RSEQ")) return false;
    const uint32_t data = notes.u32(0x10);
    if (!notes.is(data, "DATA")) return false;
    begin = data + notes.u32(data + 8);
    return begin + start < notes.d.size();
  }

  bool region(int bank, int program, int key, int velocity, NwRegion& out) override {
    if (bank <= -2) return waveSound(-2 - bank, out);
    const Bytes* b = bankOf(bank);
    if (!b) return false;
    const uint32_t base = b->u32(0x10) + 8;  // (the DATA block's own)
    if (program < 0 || uint32_t(program) >= b->u32(base)) return false;
    uint32_t ref = base + 4 + uint32_t(program) * 8;
    for (int level = 0; level < 4; ++level) {
      if (!b->has(ref, 8) || !b->u8(ref)) return false;
      const int kind = b->u8(ref + 1);
      const uint32_t at = base + b->u32(ref + 4);
      const int value = level == 0 ? key : velocity;
      if (kind == 1) {
        // The wave and how it is played.
        if (!b->has(at, 20)) return false;
        out.archive = uint32_t(bank), out.wave = b->u32(at);
        out.attack = b->u8(at + 4), out.decay = b->u8(at + 5), out.sustain = b->u8(at + 6), out.release = b->u8(at + 7), out.hold = b->u8(at + 8);
        out.key = b->u8(at + 12) & 127, out.volume = b->u8(at + 13), out.pan = b->u8(at + 14), out.pitch = b->f32(at + 16);
        if (!(out.pitch > 0.01 && out.pitch < 100)) out.pitch = 1;
        return true;
      }
      if (kind == 2) {
        const uint32_t n = b->u8(at);
        uint32_t i = 0;
        while (i < n && value > b->u8(at + 1 + i)) ++i;
        if (i >= n) return false;
        ref = at + ((n + 1 + 3) & ~3u) + i * 8;
      } else if (kind == 3) {
        const int low = b->u8(at), high = b->u8(at + 1);
        if (value < low || value > high) return false;
        ref = at + 4 + uint32_t(value - low) * 8;
      } else {
        return false;
      }
    }
    return false;
  }

protected:
  bool describe(const NwRegion& r, NwWave& w) override {
    // The waves beside the bank's file: an RWAR, its list, then the RWAV.
    const uint32_t e = r.archive & kOwnFile ? 0 : entry(1, r.archive);
    const auto f = r.archive & kOwnFile ? files_.find(r.archive & ~kOwnFile) : e ? files_.find(info_.u32(e + 4)) : files_.end();
    if (f == files_.end() || f->second.waves < 0 || f->second.wavesSize < 0x40) return false;
    const int64_t war = f->second.waves;
    auto found = lists_.find(r.archive);
    if (found == lists_.end()) {
      Bytes head, list;
      head.big = list.big = true;
      int64_t data = -1;
      if (take(*file_, war, 0x20, head.d) && head.is(0, "RWAR") && take(*file_, war + head.u32(0x10), head.u32(0x14), list.d) && list.is(0, "TABL")) data = war + head.u32(0x18);
      found = lists_.emplace(r.archive, std::make_pair(std::move(list), data)).first;
    }
    const Bytes& list = found->second.first;
    if (found->second.second < 0 || r.wave >= list.u32(8)) return false;
    const int64_t file = found->second.second + list.u32(12 + size_t(r.wave) * 12 + 4);
    Bytes h;
    h.big = true;
    if (!take(*file_, file, std::min<int64_t>(0x200, file_->size() - file), h.d) || !h.is(0, "RWAV")) return false;
    const uint32_t info = h.u32(0x10) + 8, data = h.u32(0x18) + 8;
    const int format = h.u8(info);
    w.in = file_, w.loops = h.u8(info + 1) != 0, w.channels = h.u8(info + 2) > 1 ? 2 : 1;
    w.rate = double(uint32_t(h.u8(info + 3)) << 16 | h.u16(info + 4));
    uint32_t loop = h.u32(info + 8), end = h.u32(info + 12);
    if (format == 2) {
      // (For these the places are counted in halves of a byte, the frames' heads among them.)
      auto frames = [](uint32_t nibbles) { return nibbles / 16 * 14 + (nibbles % 16 > 2 ? nibbles % 16 - 2 : 0); };
      loop = frames(loop), end = frames(end) + 1;
    }
    w.coding = format == 0 ? 0 : format == 1 ? 3 : 2, w.loopStart = loop, w.frames = end;
    if (format > 2 || w.frames == 0 || w.frames > (64u << 20) || w.rate < 1000 || w.rate > 200000) return false;
    const uint32_t table = info + h.u32(info + 0x10);
    for (int c = 0; c < w.channels; ++c) {
      const uint32_t one = info + h.u32(table + uint32_t(c) * 4);
      if (!h.has(one, 8)) return false;
      w.data[c] = file + data + h.u32(one);
      if (format == 2) {
        const uint32_t dsp = info + h.u32(one + 4);
        if (!h.has(dsp, 40)) return false;
        for (uint32_t i = 0; i < 16; ++i) w.coef[c][i] = int16_t(h.u16(dsp + i * 2));
        w.before[c][0] = int16_t(h.u16(dsp + 36)), w.before[c][1] = int16_t(h.u16(dsp + 38));
      }
    }
    return true;
  }

private:
  static constexpr uint32_t kOwnFile = 0x80000000u;  // (a region's archive: a file's own waves, not a bank's)

  uint32_t count(int table) const { const auto t = tables_.find(table); return t == tables_.end() ? 0 : std::min<uint32_t>(info_.u32(t->second), 200000); }
  uint32_t entry(int table, uint32_t i) const {
    if (i >= count(table)) return 0;
    const uint32_t at = tables_.at(table) + 4 + i * 8;
    return info_.u8(at) ? 8 + info_.u32(at + 4) : 0;
  }

  // A sound that is one wave: its file (RWSD) says which wave and how, the first note of its entry.
  bool waveSound(int index, NwRegion& out) {
    const uint32_t s = entry(0, uint32_t(index));
    if (!s || info_.u8(s + 0x16) != 3) return false;
    const uint32_t file = info_.u32(s + 4), sub = info_.u32(8 + info_.u32(s + 0x1C));
    auto it = rwsd_.find(file);
    if (it == rwsd_.end()) {
      Bytes b;
      b.big = true;
      const auto f = files_.find(file);
      if (f == files_.end() || f->second.size > (8 << 20) || !take(*file_, f->second.at, f->second.size, b.d) || !b.is(0, "RWSD") || !b.is(b.u32(0x10), "DATA")) b.d.clear();
      it = rwsd_.emplace(file, std::move(b)).first;
    }
    const Bytes& b = it->second;
    if (b.d.empty()) return false;
    const uint32_t base = b.u32(0x10) + 8;
    if (sub >= b.u32(base) || !b.u8(base + 4 + sub * 8)) return false;
    const uint32_t e = base + b.u32(base + 4 + sub * 8 + 4);
    if (!b.has(e, 24) || !b.u8(e + 16)) return false;
    const uint32_t notes = base + b.u32(e + 20);
    if (!b.u32(notes) || !b.u8(notes + 4)) return false;
    const uint32_t at = base + b.u32(notes + 8);
    if (!b.has(at, 20)) return false;
    out = NwRegion{};
    out.archive = kOwnFile | file, out.wave = b.u32(at);
    out.attack = b.u8(at + 4), out.decay = b.u8(at + 5), out.sustain = b.u8(at + 6), out.release = b.u8(at + 7), out.hold = b.u8(at + 8);
    out.key = b.u8(at + 12) & 127, out.volume = b.u8(at + 13), out.pan = b.u8(at + 14), out.pitch = b.f32(at + 16);
    if (b.u8(e)) if (const uint32_t w = base + b.u32(e + 4); b.has(w, 4)) out.pitch *= b.f32(w);  // (and the sound's own)
    if (!(out.pitch > 0.01 && out.pitch < 100)) out.pitch = 1;
    return true;
  }
  const Bytes* bankOf(int bank) {
    auto it = banks_.find(bank);
    if (it == banks_.end()) {
      Bytes b;
      b.big = true;
      const uint32_t e = bank >= 0 ? entry(1, uint32_t(bank)) : 0;
      const auto f = e ? files_.find(info_.u32(e + 4)) : files_.end();
      if (f == files_.end() || f->second.size > (8 << 20) || !take(*file_, f->second.at, f->second.size, b.d) || !b.is(0, "RBNK") || !b.is(b.u32(0x10), "DATA")) b.d.clear();
      it = banks_.emplace(bank, std::move(b)).first;
    }
    return it->second.d.empty() ? nullptr : &it->second;
  }

  Bytes info_;
  std::map<int, uint32_t> tables_;  // 0 sounds, 1 banks, 2 players, 3 files, 4 groups
  std::map<uint32_t, Place> files_;
  std::vector<std::string> names_;
  std::map<int, Bytes> banks_;
  std::map<uint32_t, Bytes> rwsd_;
  std::map<uint32_t, std::pair<Bytes, int64_t>> lists_;
};

} // namespace

std::shared_ptr<NwArchive> openNwArchive(std::shared_ptr<Source> file, NwBeside beside) {
  uint8_t h[8];
  if (!file || file->size() < 0x40 || !file->read(0, h, 8)) return nullptr;
  if (std::memcmp(h, "CSAR", 4) == 0 || std::memcmp(h, "FSAR", 4) == 0) {
    auto a = std::make_shared<CafeArchive>();
    return a->open(std::move(file), std::move(beside)) ? a : nullptr;
  }
  if (std::memcmp(h, "RSAR", 4) == 0) {
    auto a = std::make_shared<RevoArchive>();
    return a->open(std::move(file), std::move(beside)) ? a : nullptr;
  }
  return nullptr;
}

std::vector<NwSequence> nwSequences(NwArchive& archive) { return archive.sequences(); }

namespace {

constexpr double kStep = 0.005;  // the driver's round, in seconds
constexpr double kSamplesPerTick = NwSeqPlayer::kRate * kStep;
constexpr double kQuiet = -904 * 128;
constexpr int kVoices = 64;

double squareGain(double v) { return v <= 0 ? 0 : v * v / (127.0 * 127.0); }
int attackRate(int a) {
  static const uint8_t last[19] = {0x00, 0x01, 0x05, 0x0E, 0x1A, 0x26, 0x33, 0x3F, 0x49, 0x54, 0x5C, 0x64, 0x6D, 0x74, 0x7B, 0x7F, 0x84, 0x89, 0x8F};
  a &= 127;
  return a >= 0x6D ? last[0x7F - a] : 0xFF - a;
}
double fallRate(int f) {
  f &= 127;
  return f == 127 ? 65535 : f == 126 ? 0x3C00 : f < 50 ? f * 2 + 1 : double(0x1E00) / (126 - f);
}
double sustainLevel(int s) { return s <= 0 ? kQuiet : std::max(kQuiet, 400.0 * std::log10((s & 127) / 127.0) * 128); }

// A number that goes to another one over some time.
struct Slide {
  double now = 0, goal = 0;
  int left = 0;
  void set(double v, int ticks) { goal = v, left = ticks; if (ticks <= 0) now = v, left = 0; }
  void step() { if (left > 0) now += (goal - now) / left, --left; }
};

enum class Phase : uint8_t { Off, Attack, Hold, Decay, Sustain, Release };

struct Voice {
  Phase phase = Phase::Off;
  const NwWave* wave = nullptr;
  NwRegion region;
  int track = -1, key = 60, duration = -1;
  double velocity = 1, ampl = kQuiet, position = 0, advance = 0, left = 0, right = 0;
  int attack = 0, holdLeft = 0;
  double decay = 0, sustain = 0, release = 0;
  double sweep = 0, sweepAll = 0, sweepLeft = 0;
  bool sweepByTicks = false;
  int lfoWait = 0;
  double lfo = 0;
  uint32_t age = 0;
  int64_t begun = 0;
};

struct SeqTrack {
  bool active = false, noteWait = true, tie = false, held = false, condition = true, porta = false, muted = false, damper = false, mono = false;
  uint32_t pos = 0;
  int wait = 0, program = 0, bank = 0, transpose = 0, bendRange = 2, portaKey = 60, portaTime = 0, sweep = 0;
  int attack = -1, decay = -1, sustain = -1, release = -1, hold = -1;
  int modDepth = 0, modSpeed = 16, modType = 0, modRange = 1, modDelay = 0, velocityRange = 127;
  Slide volume{127, 127, 0}, expression{127, 127, 0}, pan{64, 64, 0}, startPan{64, 64, 0}, bend;
  int tied = -1, sp = 0;
  std::array<uint32_t, 8> stack{};
  std::array<int, 8> loops{};
  std::array<int16_t, 16> own{};
  SeqTrack() { own.fill(-1); }
};

} // namespace

struct NwPlayback {
  std::array<SeqTrack, 16> tracks;
  std::array<Voice, kVoices> voices;
  std::array<int16_t, 32> shared{};
  double tempo = 120, beat = 48, mainVolume = 127, toNext = 0, tickClock = 0;
  int64_t produced = 0;
  uint32_t ages = 0, random = 0x12345678;
  bool finished = false;
  NwPlayback() { tracks[0].active = true; shared.fill(-1); }
};

struct NwSeqPlayer::State : NwPlayback {
  std::shared_ptr<NwArchive> archive;
  Bytes notes;
  uint32_t base = 0, startAt = 0;
  std::array<int, 4> banks{};
  int index = 0, volume = 127;
  int64_t stopAt = -1, fadeFrom = -1, fadeSamples = 0;
  bool ok = false;

  // While it is only measured.
  bool measuring = false;
  int64_t ticks = 0;
  std::map<std::pair<int, uint32_t>, int64_t> seen;
  struct Round { int64_t from = -1, to = -1; };
  std::array<Round, 16> rounds;

  int nextRandom(int low, int high) {
    random = random * 1664525u + 1013904223u;
    return high > low ? low + int((random >> 16) % uint32_t(high - low + 1)) : low;
  }
  uint8_t u8(SeqTrack& t) { return notes.u8(base + t.pos++); }
  uint32_t u24(SeqTrack& t) { const uint32_t a = u8(t), b = u8(t), c = u8(t); return a << 16 | b << 8 | c; }
  int16_t s16(SeqTrack& t) { const uint32_t a = u8(t), b = u8(t); return int16_t(a << 8 | b); }  // (the notes themselves have the high half first everywhere)
  int vlv(SeqTrack& t) {
    int v = 0;
    for (int i = 0; i < 4; ++i) { const uint8_t b = u8(t); v = v << 7 | (b & 127); if (!(b & 128)) break; }
    return v;
  }
  int16_t& variable(int track, int i) { return i < 16 ? shared[size_t(i & 15)] : i < 32 ? shared[size_t(16 + (i & 15))] : tracks[size_t(track)].own[size_t(i & 15)]; }

  void letGo(int track) { for (Voice& v : voices) if (v.track == track && v.phase != Phase::Off && v.phase != Phase::Release) release(v); }
  static void release(Voice& v) { v.phase = v.region.ignoreOff ? v.phase : Phase::Release; if (v.region.ignoreOff) v.duration = -1; }

  Voice& freeVoice() {
    Voice* best = &voices[0];
    for (Voice& v : voices) {
      if (v.phase == Phase::Off) return v;
      const bool a = v.phase == Phase::Release, b = best->phase == Phase::Release;
      if (a != b ? a : a ? v.ampl < best->ampl : v.age < best->age) best = &v;
    }
    return *best;
  }

  void noteOn(int index, int key, int velocity, int length) {
    SeqTrack& t = tracks[size_t(index)];
    key = std::clamp(key + t.transpose, 0, 127);
    velocity = velocity * t.velocityRange / 127;
    double from = t.sweep / 64.0;
    if (t.porta) from += t.portaKey - key;
    const int portaKey = key;
    Voice* v = nullptr;
    if (t.tie && t.tied >= 0 && voices[size_t(t.tied)].track == index && voices[size_t(t.tied)].phase != Phase::Off && voices[size_t(t.tied)].phase != Phase::Release) {
      v = &voices[size_t(t.tied)];
      v->key = key, v->velocity = squareGain(velocity);
    } else {
      NwRegion r;
      const int bank = banks[size_t(t.bank & 3)];
      if (!archive->region(bank, t.program, key, velocity, r)) { if (t.porta || true) t.portaKey = portaKey; return; }
      const NwWave* w = archive->wave(r, !measuring);
      if (!w) { t.portaKey = portaKey; return; }
      if (t.mono) letGo(index);
      v = &freeVoice();
      *v = Voice{};
      v->region = r, v->wave = w, v->track = index, v->key = key, v->velocity = squareGain(velocity);
      v->duration = t.tie || length <= 0 ? -1 : length;
      v->attack = attackRate(t.attack >= 0 ? t.attack : r.attack), v->decay = fallRate(t.decay >= 0 ? t.decay : r.decay);
      v->sustain = sustainLevel(t.sustain >= 0 ? t.sustain : r.sustain), v->release = fallRate(t.release >= 0 ? t.release : r.release);
      const int hold = t.hold >= 0 ? t.hold : r.hold;
      v->holdLeft = int((hold + 1) * (hold + 1) / 4 / 5);
      v->phase = Phase::Attack, v->lfoWait = t.modDelay, v->age = ++ages;
      if (t.tie) t.tied = int(v - voices.data());
    }
    v->sweep = from;
    if (from != 0) {
      if (t.portaTime == 0) v->sweepByTicks = true, v->sweepAll = v->sweepLeft = std::max(1, length);
      else v->sweepByTicks = false, v->sweepAll = v->sweepLeft = std::max(1.0, double(t.portaTime * t.portaTime) * std::fabs(from) / 32);
    } else v->sweepLeft = 0;
    t.portaKey = portaKey;
  }

  // One command of a track; false when the track is over.
  bool command(int index) {
    SeqTrack& t = tracks[size_t(index)];
    uint8_t cmd = u8(t);
    bool skip = false;
    int mode = 0, timed = 0;  // 1 a number by chance, 2 one that is kept; the same for how long it takes, 3 plain
    if (cmd == 0xA2) skip = !t.condition, cmd = u8(t);
    if (cmd >= 0xA3 && cmd <= 0xA5) timed = cmd == 0xA3 ? 3 : cmd == 0xA4 ? 1 : 2, cmd = u8(t);
    if (cmd == 0xA0 || cmd == 0xA1) mode = cmd == 0xA0 ? 1 : 2, cmd = u8(t);
    auto odd = [&]() { if (mode == 1) { const int a = s16(t), b = s16(t); return nextRandom(a, b); } return int(variable(index, u8(t))); };
    auto byte = [&]() { return mode ? odd() : int(u8(t)); };
    auto signedByte = [&]() { return mode ? odd() : int(int8_t(u8(t))); };
    auto half = [&]() { return mode ? odd() : int(s16(t)); };
    auto length = [&]() { return mode ? odd() : vlv(t); };
    auto over = [&]() { if (!timed) return 0; if (timed == 3) return int(s16(t)); if (timed == 1) { const int a = s16(t), b = s16(t); return nextRandom(a, b); } return int(variable(index, u8(t))); };

    if (cmd < 0x80) {
      const int velocity = u8(t), n = length();
      over();
      if (skip) return true;
      if (!t.muted) noteOn(index, cmd, velocity, n);
      if (t.noteWait) t.wait = n, t.held = n == 0;
      return true;
    }
    if (cmd == 0xF0) {
      const uint8_t what = u8(t);
      if (what >= 0xE0) { half(); return true; }
      if (what >= 0xA0) { byte(); return true; }
      const int which = u8(t), value = half();
      if (skip) return true;
      int16_t& v = variable(index, which);
      switch (what) {
        case 0x80: v = int16_t(value); break;
        case 0x81: v = int16_t(v + value); break;
        case 0x82: v = int16_t(v - value); break;
        case 0x83: v = int16_t(v * value); break;
        case 0x84: if (value) v = int16_t(v / value); break;
        case 0x85: v = int16_t(value >= 0 ? v << std::min(value, 15) : v >> std::min(-value, 15)); break;
        case 0x86: v = int16_t(value >= 0 ? nextRandom(0, value) : -nextRandom(0, -value)); break;
        case 0x88: v = int16_t(v & value); break;
        case 0x89: v = int16_t(v | value); break;
        case 0x8A: v = int16_t(v ^ value); break;
        case 0x8B: v = int16_t(~value); break;
        case 0x8C: if (value) v = int16_t(v % value); break;
        case 0x90: t.condition = v == value; break;
        case 0x91: t.condition = v >= value; break;
        case 0x92: t.condition = v > value; break;
        case 0x93: t.condition = v <= value; break;
        case 0x94: t.condition = v < value; break;
        case 0x95: t.condition = v != value; break;
        default: break;
      }
      return true;
    }
    if (cmd >= 0xB0 && cmd <= 0xDF) {
      const int v = cmd == 0xC3 || cmd == 0xC4 || cmd == 0xB1 ? signedByte() : byte(), during = over();
      if (skip) return true;
      switch (cmd) {
        case 0xB0: beat = std::max(1, v); break;
        case 0xB1: t.hold = v; break;
        case 0xB2: t.mono = v != 0; if (t.mono) letGo(index); break;
        case 0xB3: t.velocityRange = v; break;
        case 0xB6: t.bank = v; break;
        case 0xC0: t.pan.set(v, during); break;
        case 0xC1: t.volume.set(v, during); break;
        case 0xC2: mainVolume = v; break;
        case 0xC3: t.transpose = v; break;
        case 0xC4: t.bend.set(v, during); break;
        case 0xC5: t.bendRange = v; break;
        case 0xC7: t.noteWait = v != 0; break;
        case 0xC8: t.tie = v != 0, letGo(index), t.tied = -1; break;
        case 0xC9: t.portaKey = std::clamp(v + t.transpose, 0, 127), t.porta = true; break;
        case 0xCA: t.modDepth = v; break;
        case 0xCB: t.modSpeed = v; break;
        case 0xCC: t.modType = v; break;
        case 0xCD: t.modRange = v; break;
        case 0xCE: t.porta = v != 0; break;
        case 0xCF: t.portaTime = v; break;
        case 0xD0: t.attack = v; break;
        case 0xD1: t.decay = v; break;
        case 0xD2: t.sustain = v; break;
        case 0xD3: t.release = v; break;
        case 0xD4: if (t.sp < 8) t.stack[size_t(t.sp)] = t.pos, t.loops[size_t(t.sp)] = v, ++t.sp; break;
        case 0xD5: t.expression.set(v, during); break;
        case 0xDC: t.startPan.set(v, during); break;
        case 0xDD: t.muted = v != 0; if (v >= 2) letGo(index); break;
        case 0xDF: t.damper = v >= 64; break;
        default: break;
      }
      return true;
    }
    switch (cmd) {
      case 0x80: { const int v = length(); over(); if (!skip) t.wait = v; return true; }
      case 0x81: { const int v = length(); over(); if (!skip) t.program = v & 0x7FFF; return true; }
      case 0x88: {
        const int which = u8(t);
        const uint32_t to = u24(t);
        if (!skip && which < 16 && which != index && !tracks[size_t(which)].active) {
          SeqTrack& n = tracks[size_t(which)];
          n = SeqTrack{};
          n.active = true, n.pos = to;
        }
        return true;
      }
      case 0x89: {
        const uint32_t to = u24(t);
        if (skip) return true;
        if (measuring && to < t.pos) wentBack(index, to);
        t.pos = to;
        return true;
      }
      case 0x8A: {
        const uint32_t to = u24(t);
        if (!skip && t.sp < 8) t.stack[size_t(t.sp)] = t.pos, t.loops[size_t(t.sp)] = -1, ++t.sp, t.pos = to;
        return true;
      }
      case 0xE0: { const int v = half(); over(); if (!skip) t.modDelay = v; return true; }
      case 0xE1: { const int v = half(); over(); if (!skip) tempo = std::clamp(v, 1, 1023); return true; }
      case 0xE3: { const int v = half(); over(); if (!skip) t.sweep = v; return true; }
      case 0xFB: if (!skip) t.attack = t.decay = t.sustain = t.release = t.hold = -1; return true;
      case 0xFC: {
        if (skip || t.sp == 0) return true;
        int& n = t.loops[size_t(t.sp - 1)];
        if (measuring && n == 0) wentBack(index, t.stack[size_t(t.sp - 1)]);
        if (n == 0 || --n > 0) t.pos = t.stack[size_t(t.sp - 1)];
        else --t.sp;
        return true;
      }
      case 0xFD:
        if (skip) return true;
        while (t.sp > 0 && t.loops[size_t(t.sp - 1)] != -1) --t.sp;
        if (t.sp > 0) t.pos = t.stack[size_t(--t.sp)];
        return true;
      case 0xFE: s16(t); return true;
      case 0xFF: if (skip) return true; letGo(index); return false;
      default: break;
    }
    if (cmd >= 0xE0 && cmd < 0xF0) { half(); over(); return true; }
    return false;  // (nothing this player knows)
  }

  // A track goes back to where it was: from there on it goes round.
  void wentBack(int index, uint32_t to) {
    Round& r = rounds[size_t(index)];
    if (r.to >= 0) return;
    const auto it = seen.find({index, to});
    r.from = it == seen.end() ? 0 : it->second, r.to = ticks;
    if (r.to <= r.from) r = Round{};
  }

  void sequencer() {
    for (Voice& v : voices) {
      if (v.phase == Phase::Off) continue;
      if (v.phase != Phase::Release && v.duration > 0 && --v.duration == 0 && !(v.track >= 0 && tracks[size_t(v.track)].damper)) release(v);
      if (v.sweepByTicks && v.sweepLeft > 0) --v.sweepLeft;
    }
    for (int i = 0; i < 16; ++i) {
      SeqTrack& t = tracks[size_t(i)];
      if (!t.active) continue;
      t.volume.step(), t.expression.step(), t.pan.step(), t.startPan.step(), t.bend.step();
      if (t.held) {
        t.held = std::any_of(voices.begin(), voices.end(), [&](const Voice& v) { return v.track == i && v.phase != Phase::Off; });
        if (t.held) continue;
      }
      if (t.wait > 0) --t.wait;
      int guard = 0;
      while (t.active && t.wait == 0 && !t.held && guard++ < 4000) {
        if (measuring) seen.emplace(std::make_pair(i, t.pos), ticks);
        if (!command(i)) t.active = false;
      }
      if (guard >= 4000) t.active = false;
    }
  }

  void tick() {
    ++ticks;
    for (Voice& v : voices) {
      switch (v.phase) {
        case Phase::Attack:
          v.ampl = v.ampl * v.attack / 256;
          if (v.ampl > -32 || v.attack == 0) v.ampl = 0, v.phase = v.holdLeft > 0 ? Phase::Hold : Phase::Decay;
          break;
        case Phase::Hold: if (--v.holdLeft <= 0) v.phase = Phase::Decay; break;
        case Phase::Decay:
          v.ampl -= v.decay;
          if (v.ampl <= v.sustain) v.ampl = v.sustain, v.phase = Phase::Sustain;
          break;
        case Phase::Release:
          v.ampl -= v.release;
          if (v.ampl <= kQuiet) v.phase = Phase::Off;
          break;
        default: break;
      }
      if (v.phase == Phase::Off) continue;
      if (!v.sweepByTicks && v.sweepLeft > 0) v.sweepLeft = std::max(0.0, v.sweepLeft - 1);
      if (v.lfoWait > 0) --v.lfoWait;
      else if (v.track >= 0) v.lfo = std::fmod(v.lfo + tracks[size_t(v.track)].modSpeed * (100.0 / 256) * kStep, 1.0);
    }
    toNext += tempo * beat / 60 * kStep;
    while (toNext >= 1) toNext -= 1, sequencer();
    bool any = false;
    for (const SeqTrack& t : tracks) any |= t.active;
    for (const Voice& v : voices) any |= v.phase != Phase::Off;
    if (!any) finished = true;
    refresh();
    if (!measuring) return;
    for (Voice& v : voices) {
      if (v.phase == Phase::Off) continue;
      if (v.position == 0) v.begun = ticks;
      v.position += v.advance * kSamplesPerTick;
      if (!v.wave->loops && v.position >= double(v.wave->frames)) v.phase = Phase::Off;
    }
  }

  double wobble(const Voice& v, int type) const {
    const SeqTrack& t = tracks[size_t(v.track)];
    return v.lfoWait > 0 || !t.modDepth || t.modType != type ? 0 : std::sin(v.lfo * 6.283185307179586) * t.modDepth / 128.0 * t.modRange;
  }
  void refresh() {
    for (Voice& v : voices) {
      if (v.phase == Phase::Off || v.track < 0) continue;
      const SeqTrack& t = tracks[size_t(v.track)];
      double pitch = v.key - v.region.key + t.bend.now * t.bendRange / 128.0 + wobble(v, 0);
      if (v.sweepLeft > 0 && v.sweepAll > 0) pitch += v.sweep * v.sweepLeft / v.sweepAll;
      v.advance = std::min(4096.0, v.wave->rate * v.region.pitch * std::exp2(pitch / 12.0) / NwSeqPlayer::kRate);
      if (measuring) continue;
      double gain = v.velocity * (v.region.volume / 127.0) * squareGain(t.volume.now) * squareGain(t.expression.now) * squareGain(mainVolume) * (volume / 127.0);
      gain *= std::pow(10.0, (v.ampl / 128 + wobble(v, 1) * 60) / 200.0);
      const double side = std::clamp((t.pan.now + t.startPan.now + v.region.pan - 192) / 63.0 + wobble(v, 2), -1.0, 1.0);
      if (v.wave->channels > 1) v.left = gain * std::min(1.0, 1 - side), v.right = gain * std::min(1.0, 1 + side);
      else v.left = gain * std::sqrt((1 - side) / 2), v.right = gain * std::sqrt((1 + side) / 2);
    }
  }

  void mix(int32_t& left, int32_t& right, int frames = 1) {
    double l = 0, r = 0;
    for (Voice& v : voices) {
      if (v.phase == Phase::Off || v.track < 0) continue;
      const NwWave& w = *v.wave;
      const size_t at = size_t(v.position);
      if (at >= w.frames || w.pcm[0].empty()) { v.phase = Phase::Off; continue; }
      const double part = v.position - double(at);
      const size_t next = at + 1 < w.frames ? at + 1 : w.loops ? w.loopStart : at;
      const double a = w.pcm[0][at] + (w.pcm[0][next] - w.pcm[0][at]) * part;
      l += a * v.left;
      r += (w.channels > 1 ? w.pcm[1][at] + (w.pcm[1][next] - w.pcm[1][at]) * part : a) * v.right;
      v.position += v.advance * frames;
      if (v.position >= double(w.frames)) {
        if (w.loops) v.position = w.loopStart + std::fmod(v.position - w.frames, double(w.frames - w.loopStart));
        else v.phase = Phase::Off;
      }
    }
    left += int32_t(std::clamp(l, -2e9, 2e9)), right += int32_t(std::clamp(r, -2e9, 2e9));
  }
};

NwSeqPlayer::NwSeqPlayer(std::shared_ptr<NwArchive> archive, int index, int loops, double fadeSeconds) : state_(std::make_unique<State>()) {
  State& s = *state_;
  s.archive = std::move(archive), s.index = index;
  s.ok = s.archive && s.archive->sequence(index, s.notes, s.base, s.startAt, s.banks, s.volume);
  s.tracks[0].pos = s.startAt;
  if (!s.ok || loops <= 0) return;
  int64_t length = 0, from = 0, to = 0;
  NwSeqPlayer(s.archive, index, 0, 0).measure(length, from, to);
  if (to > from && from >= 0) s.fadeSamples = int64_t(fadeSeconds * kRate), s.fadeFrom = to + (to - from) * (loops - 1), s.stopAt = s.fadeFrom + s.fadeSamples;
  else s.stopAt = length > 0 ? length : -1;
}
NwSeqPlayer::~NwSeqPlayer() = default;
bool NwSeqPlayer::ok() const { return state_->ok; }
int64_t NwSeqPlayer::position() const { return state_->produced; }

void NwSeqPlayer::seek(int64_t sample) {
  State& s = *state_;
  if (!s.ok) return;
  if (sample < s.produced) static_cast<NwPlayback&>(s) = NwPlayback{}, s.tracks[0].pos = s.startAt;
  seekSequence(s, sample, s.tickClock, kSamplesPerTick, &State::tick);
}

void NwSeqPlayer::measure(int64_t& length, int64_t& loopStart, int64_t& loopEnd) {
  State& s = *state_;
  length = loopStart = loopEnd = -1;
  if (!s.ok) return;
  s.measuring = true;
  const int64_t limit = int64_t(15 * 60 / kStep);
  // It goes round when every track that is still there does; the longest round is the song's.
  auto rounds = [&]() {
    bool all = false;
    for (size_t i = 0; i < 16; ++i) {
      if (!s.tracks[i].active) continue;
      if (s.rounds[i].to < 0) {
        // (A track that only holds a note on a wave that goes round: that is its song.)
        const bool holds = s.tracks[i].held && std::any_of(s.voices.begin(), s.voices.end(), [&](const Voice& v) { return v.track == int(i) && v.phase != Phase::Off && v.phase != Phase::Release && v.wave->loops; });
        if (!holds) return false;
      }
      all = true;
    }
    return all;
  };
  while (!s.finished && s.ticks < limit) {
    s.tick();
    if ((s.ticks & 15) == 0 && rounds()) break;
  }
  if (s.finished) { length = int64_t(double(s.ticks) * kSamplesPerTick); return; }
  int64_t from = -1, to = -1;
  for (size_t i = 0; i < 16; ++i) {
    const auto& r = s.rounds[i];
    if (s.tracks[i].active && r.to >= 0 && r.to - r.from > to - from) from = r.from, to = r.to;
  }
  if (to >= 0) { loopStart = int64_t(double(from) * kSamplesPerTick), length = loopEnd = int64_t(double(to) * kSamplesPerTick); return; }
  for (const Voice& v : s.voices) if (v.phase != Phase::Off && v.wave && v.wave->loops && v.advance > 0) {
    const double begin = double(v.begun) * kSamplesPerTick, end = begin + v.wave->frames / v.advance;
    if (int64_t(end) > length) loopStart = int64_t(begin + v.wave->loopStart / v.advance), length = loopEnd = int64_t(end);
  }
}

int NwSeqPlayer::render(int16_t* stereo, int frames) {
  State& s = *state_;
  if (!s.ok) return 0;
  int written = 0;
  while (written < frames) {
    if (s.stopAt >= 0 && s.produced >= s.stopAt) break;
    if (s.finished && s.stopAt < 0) break;
    while (s.tickClock <= 0) s.tick(), s.tickClock += kSamplesPerTick;
    s.tickClock -= 1;
    int32_t left = 0, right = 0;
    s.mix(left, right);
    double gain = 0.4;
    if (s.fadeFrom >= 0 && s.produced > s.fadeFrom && s.fadeSamples > 0) gain *= std::max(0.0, 1.0 - double(s.produced - s.fadeFrom) / double(s.fadeSamples));
    stereo[written * 2] = int16_t(std::clamp(left * gain, -32768.0, 32767.0));
    stereo[written * 2 + 1] = int16_t(std::clamp(right * gain, -32768.0, 32767.0));
    ++s.produced, ++written;
  }
  return written;
}

} // namespace gamemusic
