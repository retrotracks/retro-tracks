// A game's music without the game: every song is played through once while what it reads is written down, and only
// those bytes go into a file of our own, under the names the game's files have. Played from that file the songs are the
// same to the last bit: the same readers and players do it. (A Game Boy, NES or Super Nintendo song is a small file
// already, in a format other players know too: .vgm, .spc.)
//
// The file: "RSMUSIC1", the place of the index (8 bytes), the pieces, the index (zlib). The index: what the app wrote
// about it, the console's format, and the files: path, size, place on the disc, and their pieces (where in the file, how long, where here,
// how long here; as long as before = as it is, shorter = zlib). What is missing reads as zeros.
#include "amiga.h"
#include "readers.h"

#include "../packs/packs.h"

#include <zlib.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <set>

namespace gamemusic {

namespace {

constexpr char kMagic[] = "RSMUSIC1";
constexpr int64_t kGap = 8 << 10;       // what lies between two pieces no further apart comes along
constexpr int64_t kPiece = 256 << 10;

struct Wanted {
  std::mutex lock;
  std::map<int64_t, int64_t> ranges;  // from, to
  std::shared_ptr<std::vector<uint8_t>> pages;
  int64_t size = 0, offset = 0;
  std::atomic<uint64_t> reads{0};
  uint64_t seen = 0;  // of them, when it was last asked (Recorder::others)

  void add(int64_t from, int64_t to) {
    std::lock_guard hold(lock);
    auto next = ranges.upper_bound(from);
    if (next != ranges.begin()) {
      auto before = std::prev(next);
      if (before->second + kGap >= from) {
        if (before->second >= to) return;
        from = before->first, next = before;
      }
    }
    while (next != ranges.end() && next->first <= to + kGap) to = std::max(to, next->second), next = ranges.erase(next);
    ranges[from] = to;
  }
};

class Recording : public Source {
public:
  Recording(std::shared_ptr<Source> base, std::shared_ptr<Wanted> wanted) : base_(std::move(base)), wanted_(std::move(wanted)) {}
  int64_t size() const override { return base_->size(); }
  bool read(int64_t offset, void* to, size_t length) override {
    if (!length) return true;
    if (!base_->read(offset, to, length)) return false;
    if (!paged_) wanted_->add(offset, offset + int64_t(length));
    ++wanted_->reads;
    return true;
  }
  std::shared_ptr<std::vector<uint8_t>> pages() override {
    std::lock_guard hold(wanted_->lock);
    if (!wanted_->pages) wanted_->pages = std::make_shared<std::vector<uint8_t>>(size_t(std::max<int64_t>(base_->size(), 32 << 20) / kUsedPage + 2));
    paged_ = true;
    return wanted_->pages;
  }

private:
  std::shared_ptr<Source> base_;
  std::shared_ptr<Wanted> wanted_;
  bool paged_ = false;
};

// Sits in front of the game while its songs are played.
class Recorder : public Container {
public:
  explicit Recorder(std::shared_ptr<Container> game) : game_(std::move(game)) {
    const std::lock_guard hold(game_->noteLock);
    const auto path = game_->notes.find("path");
    if (path != game_->notes.end()) notes["path"] = path->second;
    // (An Amiga's CD: its songs are played as an Amiga's.)
    if (const auto cd = game_->notes.find("amigacd"); cd != game_->notes.end()) notes["amigacd"] = cd->second;
  }
  const char* format() const override { return game_->format(); }
  const std::vector<Entry>& files() const override { return listed = true, game_->files(); }
  std::shared_ptr<Source> image() override {
    auto all = game_->image();
    return all ? recorded(kWholeDisc, std::move(all)) : nullptr;
  }
  std::shared_ptr<Source> open(const Entry& entry) override {
    if (chipSongPath(entry.path) && hasSuffix(entry.path, ".gbasong")) {
      // (The game itself plays it: it is the game that is written down.)
      const Entry* rom = game_->find(entry.path.substr(0, entry.path.rfind("/@chip~")));
      return rom ? openChipSong(open(*rom), entry.path, "") : nullptr;
    }
    auto source = game_->open(entry);
    if (!source) return nullptr;
    // (A Nintendo 64 cartridge that stays in memory is not read again: its reader marks the parts its songs need even
    // then, gamemusic/n64_music.cpp.)
    return recorded(entry.path, source);
  }
  // Was any other file read since this was last asked?
  bool others(const std::string& path) {
    std::lock_guard hold(lock_);
    bool any = false;
    for (auto& [name, w] : files_) {
      const uint64_t now = w->reads;
      any = any || (now != w->seen && name != path), w->seen = now;
    }
    return any;
  }
  mutable std::map<std::string, std::shared_ptr<Wanted>> files_;
  // A reader went through the game's list of files.
  mutable std::atomic<bool> listed{false};

protected:
  const Entry* findFolded(const std::string& path) const override {
    const Entry* e = game_->find(path);
    // (Some readers only ask whether a file is there, or where: that has to be known later too.)
    if (e) {
      std::lock_guard hold(lock_);
      auto& w = files_[e->path];
      if (!w) w = std::make_shared<Wanted>(), w->size = e->size;
      w->offset = e->offset;
    }
    return e;
  }

private:
  std::shared_ptr<Wanted> wanted(const std::string& path, int64_t size) {
    std::lock_guard hold(lock_);
    auto& w = files_[path];
    if (!w) w = std::make_shared<Wanted>(), w->size = size;
    return w;
  }
  std::shared_ptr<Source> recorded(const std::string& path, std::shared_ptr<Source> source) {
    auto w = wanted(path, source->size());
    if (const Entry* e = path == kWholeDisc ? nullptr : game_->find(path)) w->offset = e->offset;
    return std::make_shared<Recording>(std::move(source), std::move(w));
  }
  std::shared_ptr<Container> game_;
  mutable std::mutex lock_;
};

struct Piece { int64_t at = 0, place = 0; uint32_t size = 0, packed = 0; bool sound = false; };

// --- plain sound (16 bit samples, as on a CD) packed without loss: each sample is foretold from the ones before it, and
// only how far off that was is written, in as few bits as these mostly need (as FLAC does it, its simplest way) ---

constexpr int kBlock = 1024;      // samples of one channel that share an order and a width
constexpr uint32_t kOff = 40;     // this many ones: the value follows in full

struct Bits {
  std::vector<uint8_t> out;
  uint64_t held = 0;
  int count = 0;
  void put(uint32_t v, int n) {
    held = held << n | (n < 32 ? v & ((1u << n) - 1) : v), count += n;
    while (count >= 8) out.push_back(uint8_t(held >> (count - 8))), count -= 8;
  }
  void ones(uint32_t n) { for (; n >= 24; n -= 24) put(0xFFFFFF, 24); if (n) put((1u << n) - 1, int(n)); }
  void end() { if (count) put(0, 8 - count); }
};

struct ReadBits {
  const uint8_t *at, *end;
  uint64_t held = 0;
  int count = 0;
  bool ok = true;
  uint32_t get(int n) {
    while (count < n) {
      if (at >= end) ok = false;
      held = held << 8 | (at < end ? *at++ : 0), count += 8;
    }
    count -= n;
    return uint32_t(held >> count) & (n < 32 ? (1u << n) - 1 : ~0u);
  }
};

inline int32_t foretold(const int32_t* x, int order) {  // x[-1], x[-2], x[-3] are the samples before it
  return order == 0 ? 0 : order == 1 ? x[-1] : order == 2 ? 2 * x[-1] - x[-2] : 3 * x[-1] - 3 * x[-2] + x[-3];
}

// How the samples lie: bit 0 the high byte first, bit 1 two channels in turn. The way in which they follow each other best.
int lies(const uint8_t* in, size_t samples) {
  int best = 2;
  uint64_t least = ~0ull;
  for (int way = 0; way < 4; ++way) {
    const size_t apart = way & 2 ? 2 : 1;
    uint64_t sum = 0;
    for (size_t i = apart; i < samples; i += 7) {
      auto value = [&](size_t k) { return int32_t(int16_t(way & 1 ? in[k * 2] << 8 | in[k * 2 + 1] : in[k * 2 + 1] << 8 | in[k * 2])); };
      sum += uint64_t(std::abs(value(i) - value(i - apart)));
    }
    if (sum < least) least = sum, best = way;
  }
  return best;
}

// `lead` bytes come before the first whole sample pair. Empty when there is too little.
std::vector<uint8_t> packSound(const uint8_t* in, size_t size, size_t lead) {
  if (size < lead + 4096) return {};
  const size_t samples = (size - lead) / 4 * 2, tail = size - lead - samples * 2;
  const uint8_t* data = in + lead;
  const int way = lies(data, samples), channels = way & 2 ? 2 : 1;
  Bits bits;
  bits.out.reserve(size);
  bits.out.push_back(uint8_t(way));
  bits.out.insert(bits.out.end(), in, in + lead);
  bits.out.insert(bits.out.end(), data + samples * 2, data + samples * 2 + tail);
  const size_t frames = samples / size_t(channels);
  std::vector<int32_t> x[2], side(frames + 3);
  for (int c = 0; c < channels; ++c) {
    x[c].assign(frames + 3, 0);
    for (size_t i = 0; i < frames; ++i) {
      const uint8_t* p = data + (i * size_t(channels) + size_t(c)) * 2;
      x[c][i + 3] = int16_t(way & 1 ? p[0] << 8 | p[1] : p[1] << 8 | p[0]);
    }
  }
  if (channels == 2) for (size_t i = 0; i < frames + 3; ++i) side[i] = x[0][i] - x[1][i];
  for (size_t from = 0; from < frames; from += kBlock) {
    const size_t n = std::min(size_t(kBlock), frames - from);
    auto best = [&](const std::vector<int32_t>& of, int& order) {
      uint64_t least = ~0ull;
      for (int o = 0; o < 4; ++o) {
        uint64_t sum = 0;
        const int32_t* at = of.data() + 3 + from;
        for (size_t i = 0; i < n; ++i) sum += uint64_t(std::abs(int64_t(at[i]) - foretold(at + i, o)));
        if (sum < least) least = sum, order = o;
      }
      return least;
    };
    int order[3] = {};
    uint64_t cost[3] = {};
    cost[0] = best(x[0], order[0]);
    if (channels == 2) cost[1] = best(x[1], order[1]), cost[2] = best(side, order[2]);
    const bool apart = channels == 2 && cost[2] < cost[1];
    if (channels == 2) bits.put(apart, 1);
    for (int c = 0; c < channels; ++c) {
      const int k = c == 1 && apart ? 2 : c;
      const int32_t* at = (k == 2 ? side : x[k]).data() + 3 + from;
      int width = 0;
      while (width < 18 && (uint64_t(n) << (width + 1)) < cost[k] * 2) ++width;
      bits.put(uint32_t(order[k]), 2), bits.put(uint32_t(width), 5);
      for (size_t i = 0; i < n; ++i) {
        const int32_t d = at[i] - foretold(at + i, order[k]);
        const uint32_t v = uint32_t(d) << 1 ^ uint32_t(d >> 31), high = v >> width;
        if (high >= kOff) bits.ones(kOff), bits.put(v, 24);
        else bits.ones(high), bits.put(0, 1), bits.put(v & ((1u << width) - 1), width);
      }
    }
    if (bits.out.size() > size) return {};
  }
  bits.end();
  return std::move(bits.out);
}

bool unpackSound(const uint8_t* in, size_t packed, uint8_t* out, size_t size, size_t lead) {
  if (size < lead + 4096) return false;
  const size_t samples = (size - lead) / 4 * 2, tail = size - lead - samples * 2;
  if (packed < 1 + lead + tail) return false;
  const int way = in[0], channels = way & 2 ? 2 : 1;
  std::memcpy(out, in + 1, lead), std::memcpy(out + lead + samples * 2, in + 1 + lead, tail);
  ReadBits bits{in + 1 + lead + tail, in + packed};
  const size_t frames = samples / size_t(channels);
  std::vector<int32_t> x[2], side(channels == 2 ? frames + 3 : 0);
  for (int c = 0; c < channels; ++c) x[c].assign(frames + 3, 0);
  for (size_t from = 0; from < frames; from += kBlock) {
    const size_t n = std::min(size_t(kBlock), frames - from);
    const bool apart = channels == 2 && bits.get(1);
    for (int c = 0; c < channels; ++c) {
      auto& of = c == 1 && apart ? side : x[c];
      const int order = int(bits.get(2)), width = int(bits.get(5));
      if (width > 18) return false;
      for (size_t i = 0; i < n; ++i) {
        uint32_t high = 0;
        while (high < kOff && bits.get(1)) ++high;
        const uint32_t v = high >= kOff ? bits.get(24) : high << width | bits.get(width);
        int32_t* at = of.data() + 3 + from + i;
        *at = int32_t(uint32_t(foretold(at, order)) + (v >> 1 ^ (0 - (v & 1))));
      }
      if (!bits.ok) return false;
    }
    for (size_t i = from + 3; i < from + n + 3 && channels == 2; ++i) if (apart) x[1][i] = x[0][i] - side[i]; else side[i] = x[0][i] - x[1][i];
  }
  for (int c = 0; c < channels; ++c) for (size_t i = 0; i < frames; ++i) {
    uint8_t* p = out + lead + (i * size_t(channels) + size_t(c)) * 2;
    p[way & 1 ? 1 : 0] = uint8_t(x[c][i + 3]), p[way & 1 ? 0 : 1] = uint8_t(x[c][i + 3] >> 8);
  }
  return true;
}

size_t leadOf(int64_t at) { return size_t((4 - at % 4) % 4); }

void put32(std::vector<uint8_t>& out, uint32_t v) { for (int i = 0; i < 4; ++i) out.push_back(uint8_t(v >> i * 8)); }
void put64(std::vector<uint8_t>& out, uint64_t v) { put32(out, uint32_t(v)), put32(out, uint32_t(v >> 32)); }
void putText(std::vector<uint8_t>& out, const std::string& s) { put32(out, uint32_t(s.size())), out.insert(out.end(), s.begin(), s.end()); }

// What the pieces of one file say together.
class Pieces : public Source {
public:
  Pieces(std::shared_ptr<Source> file, std::shared_ptr<const std::vector<Piece>> list, int64_t size) : file_(std::move(file)), list_(std::move(list)), size_(size) {}
  int64_t size() const override { return size_; }
  bool read(int64_t offset, void* to, size_t length) override {
    if (!liesIn(offset, length, size_)) return false;
    auto* out = static_cast<uint8_t*>(to);
    std::memset(out, 0, length);
    std::lock_guard hold(lock_);
    auto p = std::upper_bound(list_->begin(), list_->end(), offset, [](int64_t at, const Piece& x) { return at < x.at; });
    if (p != list_->begin()) --p;
    for (; p != list_->end() && p->at < offset + int64_t(length); ++p) {
      const int64_t from = std::max(offset, p->at), end = std::min(offset + int64_t(length), p->at + int64_t(p->size));
      if (from >= end) continue;
      if (p->packed == p->size) {
        if (!file_->read(p->place + (from - p->at), out + (from - offset), size_t(end - from))) return false;
        continue;
      }
      if (held_ != &*p) {
        std::vector<uint8_t> packed(p->packed);
        plain_.resize(p->size);
        uLongf n = p->size;
        held_ = nullptr;
        if (!file_->read(p->place, packed.data(), packed.size())) return false;
        if (p->sound ? !unpackSound(packed.data(), packed.size(), plain_.data(), plain_.size(), leadOf(p->at)) : uncompress(plain_.data(), &n, packed.data(), uLong(packed.size())) != Z_OK || n != p->size) return false;
        held_ = &*p;
      }
      std::memcpy(out + (from - offset), plain_.data() + (from - p->at), size_t(end - from));
    }
    return true;
  }

private:
  std::shared_ptr<Source> file_;
  std::shared_ptr<const std::vector<Piece>> list_;
  int64_t size_;
  std::mutex lock_;
  const Piece* held_ = nullptr;
  std::vector<uint8_t> plain_;
};

class Kept : public Container {
public:
  static std::unique_ptr<Kept> open(std::shared_ptr<Source> file) {
    uint8_t head[16];
    if (!file || file->size() < 24 || !file->read(0, head, sizeof head) || std::memcmp(head, kMagic, 8) != 0) return nullptr;
    const int64_t at = int64_t(le64(head + 8)), packed = file->size() - at - 8;
    uint8_t length[8];
    if (at < 16 || packed < 8 || packed > (64 << 20) || !file->read(at, length, 8)) return nullptr;
    const uint64_t whole = le64(length);
    if (whole > (256 << 20)) return nullptr;
    std::vector<uint8_t> in(size_t(packed), 0), index(size_t(whole), 0);
    uLongf n = uLongf(whole);
    if (!file->read(at + 8, in.data(), in.size()) || uncompress(index.data(), &n, in.data(), uLong(in.size())) != Z_OK || n != whole) return nullptr;
    size_t p = 0;
    bool good = true;
    auto u32 = [&]() -> uint32_t { if (p + 4 > index.size()) return good = false, 0; p += 4; return le32(index.data() + p - 4); };
    auto u64 = [&]() -> uint64_t { const uint64_t low = u32(); return low | uint64_t(u32()) << 32; };
    auto text = [&]() -> std::string { const uint32_t l = u32(); if (!good || p + l > index.size()) return good = false, ""; p += l; return {reinterpret_cast<const char*>(index.data()) + p - l, l}; };
    auto out = std::unique_ptr<Kept>(new Kept);
    out->file_ = file;
    out->about_ = text(), out->format_ = text();
    const uint32_t count = u32();
    for (uint32_t i = 0; i < count && good; ++i) {
      Entry e;
      e.path = text(), e.size = int64_t(u64()), e.offset = int64_t(u64());
      const uint32_t pieces = u32();
      auto list = std::make_shared<std::vector<Piece>>();
      for (uint32_t k = 0; k < pieces && good; ++k) {
        Piece x;
        x.at = int64_t(u64()), x.size = u32(), x.place = int64_t(u64()), x.packed = u32(), x.sound = x.packed >> 31, x.packed &= ~(1u << 31);
        if (x.at < 0 || x.at + int64_t(x.size) > e.size || x.place < 16 || x.place + int64_t(x.packed) > at || x.size > kPiece || x.packed > x.size) good = false;
        if (!list->empty() && x.at < list->back().at + int64_t(list->back().size)) good = false;
        list->push_back(x);
      }
      if (e.path.rfind(kAmigaCd, 0) == 0) out->notes["amigacd"] = std::make_shared<bool>(true);
      out->entries_.push_back(e), out->pieces_.emplace(e.path, std::move(list));
    }
    return good ? std::move(out) : nullptr;
  }
  const char* format() const override { return format_.c_str(); }
  const std::vector<Entry>& files() const override { return entries_; }
  std::shared_ptr<Source> open(const Entry& entry) override {
    if (chipSongPath(entry.path) && hasSuffix(entry.path, ".gbasong")) {
      const Entry* rom = find(entry.path.substr(0, entry.path.rfind("/@chip~")));
      return rom ? openChipSong(open(*rom), entry.path, "") : nullptr;
    }
    const auto found = pieces_.find(entry.path);
    return found == pieces_.end() ? nullptr : std::make_shared<Pieces>(file_, found->second, entry.size);
  }
  std::shared_ptr<Source> image() override {
    const Entry* all = find(kWholeDisc);
    return all ? open(*all) : nullptr;
  }
  const std::string& about() const { return about_; }

protected:
  const Entry* findFolded(const std::string& path) const override {
    if (const Entry* e = Container::findFolded(path)) return e;
    if (!chipSongPath(path) || !hasSuffix(path, ".gbasong")) return nullptr;
    const std::string rom = path.substr(0, path.rfind("/@chip~"));
    const Entry* e = Container::findFolded(rom);
    if (!e) return nullptr;
    std::lock_guard hold(lock_);
    return &made_.emplace(path, Entry{path, -1, e->size}).first->second;
  }

private:
  std::shared_ptr<Source> file_;
  std::string about_, format_;
  std::vector<Entry> entries_;
  std::map<std::string, std::shared_ptr<const std::vector<Piece>>> pieces_;
  mutable std::mutex lock_;
  mutable std::map<std::string, Entry> made_;
};

uint64_t soundOf(const int16_t* block, int frames, uint64_t print) {
  for (int i = 0; i < frames * 2; ++i) print = (print ^ uint16_t(block[i])) * 1099511628211ull;
  return print;
}

// Plays a song from its beginning to its end (or only its first seconds); how its first seconds sound, and a second further
// on where that is quickly reached (a recorded song). 0 = it does not play.
uint64_t hear(Container& from, const Track& track, bool all, const std::function<bool()>& more) {
  Player player(from, track, false);
  if (!player.ok()) return 0;
  std::vector<int16_t> block(4096 * 2);
  const int64_t first = 3 * int64_t(std::max(8000, player.sampleRate())), most = int64_t(std::max(8000, player.sampleRate())) * 60 * 60;
  int64_t done = 0;
  uint64_t print = 1469598103934665603ull;
  while (done < (all ? most : first)) {
    const int n = player.render(block.data(), int(std::min<int64_t>(4096, done < first ? first - done : 4096)));
    if (n <= 0) break;
    if (done < first) print = soundOf(block.data(), n, print);
    done += n;
    if ((done & 0xFFFFF) < 4096 && !more()) return 0;
  }
  if (done >= first && track.play > 6 && player.recorded()) {
    Player later(from, track, false);
    later.seek(int64_t(track.play * .7 * later.sampleRate()));
    const int n = later.render(block.data(), 4096);
    if (n > 0) print = soundOf(block.data(), n, print);
  }
  return done ? print | 1 : 0;
}

} // namespace

std::unique_ptr<Container> openKept(const std::shared_ptr<Source>& file) { return Kept::open(file); }

std::string keptAbout(Container& kept) {
  auto* k = dynamic_cast<Kept*>(&kept);
  return k ? k->about() : "";
}

int keepMusic(const std::shared_ptr<Container>& game, const std::vector<Track>& tracks, const std::string& about, const std::string& to, const std::function<bool(int, int)>& tell) {
  Recorder recorder(game);
  const int total = int(tracks.size()) * 4 + 1;
  int reached = 0;
  const auto step = [&](int done, int all) { return tell(reached = done, all); };
  // (Stop is heard inside a song as well: finding which parts of a cartridge are needed takes a minute or two.)
  const std::function<bool()> stop = [&] { return !tell(reached, total); };
  const StopAsk asking(stop);
  std::vector<uint64_t> prints(tracks.size());
  // KEEPCOUNT=1 (the PC tool): only how many songs have a file to themselves, and how many of those read another one too.
  int counts[2] = {}, * const tally = getenv("KEEPCOUNT") ? counts : nullptr;
  for (size_t i = 0; i < tracks.size(); ++i) {
    const auto more = [&] { return step(int(i) * 3, total); };
    if (!more()) return -1;
    const Track& t = tracks[i];
    // (A file that holds nothing but this song is taken as it is; that is quicker than playing it.)
    const Entry* e = game->find(t.file);
    const bool plain = e && t.subsong <= 1 && t.play > 0 && double(e->size) <= t.play * std::max(16000, t.sampleRate) * 1.3 + (64 << 10) && !chipSongPath(t.file) && !packFile(t.file);
    recorder.others("");
    if (tally) {
      const bool there = plain && hear(recorder, t, false, more);
      bool two = there && recorder.others(e->path);
      if (two) {
        // (Its head may lie there, read once. Is it still needed far into the song?)
        Player later(recorder, t, false);
        std::vector<int16_t> block(4096 * 2);
        two = later.ok() && later.recorded() && later.render(block.data(), 256) > 0;
        recorder.others("");
        if (two) later.seek(int64_t(t.play * .85 * later.sampleRate())), later.render(block.data(), 4096), two = recorder.others(e->path);
      }
      tally[0] += there, tally[1] += two;
      if (two && tally[1] <= 2) std::printf("TWO\t%s\n", t.file.c_str());
      continue;
    }
    if (plain) {
      if (auto source = recorder.open(*e)) {
        std::vector<uint8_t> block(size_t(1) << 20);
        for (int64_t at = 0; at < e->size; at += int64_t(block.size())) if (!source->read(at, block.data(), size_t(std::min<int64_t>(int64_t(block.size()), e->size - at))) || !more()) break;
      }
    }
    prints[i] = hear(recorder, t, !plain, more);
    // (More than that file: its right side has one of its own, or its sound lies beside it. Then it is played after all.)
    if (plain && prints[i] && recorder.others(e->path)) prints[i] = hear(recorder, t, true, more);
    if (!prints[i] && !more()) return -1;
  }
  if (tally) return std::printf("KEEPCOUNT\t%d\t%d\n", tally[0], tally[1]), 0;
  const std::string unfinished = to + ".part";
  std::FILE* out = std::fopen(unfinished.c_str(), "wb");
  if (!out) return -2;
  bool good = true;
  int64_t place = 16;
  auto write = [&](const void* data, size_t size) { good = good && std::fwrite(data, 1, size, out) == size, place += int64_t(size); };
  uint8_t head[16] = {};
  std::memcpy(head, kMagic, 8);
  good = std::fwrite(head, 1, 16, out) == 16;
  std::vector<uint8_t> index;
  putText(index, about), putText(index, game->format());
  size_t count = 0;
  const size_t countAt = index.size();
  put32(index, 0);
  size_t number = 0;
  // In the game's own order. If a reader went through its list, the names of all files come along: it may tell its songs by
  // their places there (Super Mario Galaxy's are files of their own; with only the needed ones listed, others played).
  struct Named { std::string path; std::shared_ptr<Wanted> w; int64_t size = 0, offset = 0; };
  std::vector<Named> names;
  std::set<std::string> there;
  for (const Entry& e : game->files()) {
    const auto known = recorder.files_.find(e.path);
    const bool read = known != recorder.files_.end();
    if ((read || recorder.listed) && there.insert(e.path).second) names.push_back({e.path, read ? known->second : nullptr, e.size, e.offset});
  }
  for (const auto& [path, w] : recorder.files_) if (!there.count(path)) names.push_back({path, w});
  for (const auto& [path, w, size, offset] : names) {
    if (!step(int(tracks.size() * 3 + tracks.size() * number++ / names.size() / 2), total)) good = false;
    if (!good) break;
    if (!w) {
      putText(index, path), put64(index, uint64_t(size)), put64(index, uint64_t(offset)), put32(index, 0);
      ++count;
      continue;
    }
    if (w->pages) for (size_t p = 0; p < w->pages->size() && int64_t(p) * kUsedPage < w->size; ++p) if ((*w->pages)[p]) {
      const int64_t from = int64_t(p) * kUsedPage, end = std::min(w->size, from + kUsedPage);
      // (Pages next to each other become one; nothing in between is taken.)
      if (!w->ranges.empty() && w->ranges.rbegin()->second == from) w->ranges.rbegin()->second = end;
      else if (w->ranges.empty() || w->ranges.rbegin()->second < from) w->ranges[from] = end;
      else w->add(from, end);
    }
    const Entry* e = path == kWholeDisc ? nullptr : game->find(path);
    auto source = path == kWholeDisc ? game->image() : e ? game->open(*e) : nullptr;
    if (!source) continue;
    std::vector<Piece> pieces;
    for (const auto& [from, end] : w->ranges) {
      for (int64_t at = from; at < end && good; at += kPiece) {
        std::vector<uint8_t> plain(size_t(std::min(kPiece, end - at)));
        if (!source->read(at, plain.data(), plain.size())) break;
        std::vector<uint8_t> packed(compressBound(uLong(plain.size())));
        uLongf n = uLongf(packed.size());
        const bool smaller = compress2(packed.data(), &n, plain.data(), uLong(plain.size()), 6) == Z_OK && n + n / 16 < plain.size();
        // (Plain sound hardly gets smaller that way: packed as sound, where that is clearly better.)
        const auto sound = n > plain.size() / 2 ? packSound(plain.data(), plain.size(), leadOf(at)) : std::vector<uint8_t>();
        if (!sound.empty() && sound.size() + sound.size() / 16 < std::min(size_t(n), plain.size())) {
          pieces.push_back({at, place, uint32_t(plain.size()), uint32_t(sound.size()), true});
          write(sound.data(), sound.size());
          continue;
        }
        pieces.push_back({at, place, uint32_t(plain.size()), smaller ? uint32_t(n) : uint32_t(plain.size())});
        if (smaller) write(packed.data(), n);
        else write(plain.data(), plain.size());
      }
    }
    putText(index, path), put64(index, uint64_t(source->size())), put64(index, uint64_t(w->offset)), put32(index, uint32_t(pieces.size()));
    for (const Piece& p : pieces) put64(index, uint64_t(p.at)), put32(index, p.size), put64(index, uint64_t(p.place)), put32(index, p.packed | (p.sound ? 1u << 31 : 0));
    ++count;
  }
  for (int i = 0; i < 4; ++i) index[countAt + size_t(i)] = uint8_t(count >> i * 8);
  std::vector<uint8_t> packed(compressBound(uLong(index.size())));
  uLongf n = uLongf(packed.size());
  good = good && compress2(packed.data(), &n, index.data(), uLong(index.size()), 9) == Z_OK;
  const int64_t indexAt = place;
  std::vector<uint8_t> length;
  put64(length, index.size());
  write(length.data(), 8), write(packed.data(), n);
  std::vector<uint8_t> where;
  put64(where, uint64_t(indexAt));
  good = good && std::fseek(out, 8, SEEK_SET) == 0 && std::fwrite(where.data(), 1, 8, out) == 8;
  good = std::fclose(out) == 0 && good;
  // Does every song sound from it as it does from the game?
  int same = 0;
  if (good) {
    auto kept = openKept(openFile(unfinished));
    if (!kept) good = false;
    for (size_t i = 0; i < tracks.size() && good; ++i) {
      if (!step(int(tracks.size() * 7 / 2 + i / 2), total)) good = false;
      else if (prints[i]) {
        const auto always = [] { return true; };
        const uint64_t now = hear(*kept, tracks[i], false, always);
        // (The NES's noise begins anywhere: such a song is never the same twice, from the game either.)
        same += now == prints[i] || (now && hear(*game, tracks[i], false, always) != prints[i]);
      }
    }
    if (scanStopped()) good = false;
  }
  if (!good || same == 0) {
    std::remove(unfinished.c_str());
    return step(0, total) ? -2 : -1;
  }
  // (Only now the one there was before goes.)
  if (std::rename(unfinished.c_str(), to.c_str()) != 0) {
    std::remove(to.c_str());
    if (std::rename(unfinished.c_str(), to.c_str()) != 0) return -2;
  }
  return same;
}

} // namespace gamemusic
