// Games kept in zips, read where they lie: check points through the packed data give quick jumps to any spot.
#include "readers.h"

#include <array>
#include <zlib.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <filesystem>

namespace gamemusic {

bool zipEntries(Source& image, std::vector<ZipEntry>& entries) {
  const int64_t size = image.size();
  uint8_t magic[4];
  if (size < 22 || !image.read(0, magic, 4)) return false;
  const bool program = magic[0] == 'M' && magic[1] == 'Z';  // (one that unpacks itself, called .zip)
  // (0x30304B50: "made for several disks, fitted on one", as PKZIP marks it.)
  if (!program && le32(magic) != 0x04034B50u && le32(magic) != 0x08074B50u && le32(magic) != 0x30304B50u) return false;
  const size_t tail = size_t(std::min<int64_t>(size, 65557));
  std::vector<uint8_t> end(tail);
  if (!image.read(size - int64_t(tail), end.data(), tail)) return false;
  int64_t at = -1;
  for (size_t i = tail - 22 + 1; i-- > 0;) {
    if (le32(end.data() + i) == 0x06054B50u) { at = int64_t(i); break; }
  }
  if (at < 0) return false;
  int64_t count = le16(end.data() + at + 10), bytes = le32(end.data() + at + 12), start = le32(end.data() + at + 16);
  if (count == 0xFFFF || bytes == 0xFFFFFFFF || start == 0xFFFFFFFF) {
    uint8_t locator[20], end64[56];
    const int64_t where = size - int64_t(tail) + at - 20;
    if (where < 0 || !image.read(where, locator, 20) || le32(locator) != 0x07064B50u) return false;
    if (!image.read(int64_t(le64(locator + 8)), end64, 56) || le32(end64) != 0x06064B50u) return false;
    count = int64_t(le64(end64 + 32)), bytes = int64_t(le64(end64 + 40)), start = int64_t(le64(end64 + 48));
  }
  if (bytes < 0 || bytes > (256 << 20) || count < 0 || count > 2000000) return false;
  if (bytes > size) return false;
  std::vector<uint8_t> list;
  list.resize(size_t(bytes));
  // Some packers write the wrong place for the list (NFL Blitz's sound.zip: 0x2103 bytes too early) while the files'
  // own places are right; the list then lies just before the end record.
  const int64_t before = size - int64_t(tail) + at - bytes;
  if (!image.read(start, list.data(), list.size()) || list.size() < 4 || le32(list.data()) != 0x02014B50u) {
    if (before < 0 || before == start || !image.read(before, list.data(), list.size())) return false;
  }
  if (program && (list.size() < 46 || le32(list.data()) != 0x02014B50u)) return false;
  for (size_t p = 0; p + 46 <= list.size() && int64_t(entries.size()) < count;) {
    const uint8_t* e = list.data() + p;
    if (le32(e) != 0x02014B50u) break;
    const size_t name = le16(e + 28), extra = le16(e + 30), comment = le16(e + 32);
    if (p + 46 + name + extra > list.size()) break;
    ZipEntry z;
    z.method = le16(e + 10);
    z.crc = le32(e + 16);
    z.packed = le32(e + 20);
    z.size = le32(e + 24);
    z.offset = le32(e + 42);
    z.name.assign(reinterpret_cast<const char*>(e + 46), name);
    std::replace(z.name.begin(), z.name.end(), '\\', '/');
    const uint8_t* x = e + 46 + name;
    for (size_t q = 0; q + 4 <= extra;) {
      const uint16_t id = le16(x + q), length = le16(x + q + 2);
      if (q + 4 + length > extra) break;
      if (id == 1) {
        size_t r = q + 4;
        const size_t stop = r + length;
        auto wide = [&](int64_t& value) { if (value == 0xFFFFFFFF && r + 8 <= stop) value = int64_t(le64(x + r)), r += 8; };
        wide(z.size), wide(z.packed), wide(z.offset);
      }
      q += 4 + length;
    }
    if (!z.name.empty() && z.name.back() != '/' && z.size >= 0 && z.packed >= 0 && z.offset >= 0) entries.push_back(std::move(z));
    p += 46 + name + extra + comment;
  }
  // (In a program the files' places may count from where the archive begins.)
  if (program && !entries.empty() && before > start) {
    uint8_t head[4];
    if (!image.read(entries.front().offset, head, 4) || le32(head) != 0x04034B50u) for (ZipEntry& z : entries) z.offset += before - start;
  }
  return !entries.empty();
}

namespace {

constexpr size_t kWindow = 32768;

// The check points of zipped discs take 5 to 13 MB each: above a quarter of a gigabyte, those not used for longest go.
constexpr uintmax_t kPointsKept = 256u << 20;
void tidyPoints(const std::string& saved) {
  namespace fs = std::filesystem;
  std::error_code error;
  struct Kept { fs::path path; fs::file_time_type used; uintmax_t size; };
  std::vector<Kept> all;
  uintmax_t total = 0;
  for (fs::directory_iterator it(fs::path(saved).parent_path(), error), end; !error && it != end; it.increment(error)) {
    const std::string kind = it->path().extension().string();
    if (kind != ".zpt" && kind != ".part") continue;
    std::error_code e1, e2;
    Kept k{it->path(), it->last_write_time(e1), it->file_size(e2)};
    if (e1 || e2) continue;
    // (A half-written one left behind when the app was ended.)
    if (kind == ".part") {
      if (fs::file_time_type::clock::now() - k.used > std::chrono::hours(24)) fs::remove(k.path, e1);
      continue;
    }
    total += k.size;
    all.push_back(std::move(k));
  }
  std::sort(all.begin(), all.end(), [](const Kept& a, const Kept& b) { return a.used < b.used; });
  for (const Kept& k : all) {
    if (total <= kPointsKept) break;
    if (k.path == fs::path(saved)) continue;
    std::error_code e;
    if (fs::remove(k.path, e)) total -= k.size;
  }
}

struct Point {
  int64_t out = 0, in = 0;
  int bits = 0;
  std::vector<uint8_t> window;  // the 32 KB before it, packed
};

class DeflateSource : public BlockSource {
public:
  DeflateSource(std::shared_ptr<Source> packed, int64_t size, std::string saved)
      : BlockSource(size, 256 << 10, 12), packed_(std::move(packed)), saved_(std::move(saved)),
        span_(std::max<int64_t>(4 << 20, size / 400)), in_(128 << 10), window_(kWindow) {
    points_.push_back({});
    if (!saved_.empty()) loaded_ = load();
  }
  // (From the packed bytes: looking into the unpacked ones would mean unpacking it all.)
  uint64_t likeness() override {
    uint64_t h = 1469598103934665603ull ^ uint64_t(size_);
    std::array<uint8_t, 64> b;
    const int64_t whole = packed_->size();
    for (int i = 0; i < 64; ++i) {
      const size_t n = size_t(std::min<int64_t>(int64_t(b.size()), whole));
      if (!packed_->read((whole - int64_t(n)) / 63 * i, b.data(), n)) return 0;
      for (size_t k = 0; k < n; ++k) h = (h ^ b[k]) * 1099511628211ull;
    }
    return h | 1;
  }
  ~DeflateSource() override {
    if (alive_) inflateEnd(&z_);
    if (!saved_.empty() && grown_ && points_.size() > 1) save();
  }

protected:
  bool load(int64_t number, uint8_t* out) override {
    if (produce(number, out)) return true;
    // Check points of an earlier day that do not fit (a spoiled file) are forgotten, and it is tried once more without.
    if (!loaded_ || scanStopped()) return false;
    loaded_ = false;
    std::remove(saved_.c_str());
    points_.resize(1);
    if (alive_) inflateEnd(&z_);
    alive_ = false;
    return produce(number, out);
  }

private:
  bool produce(int64_t number, uint8_t* out) {
    const int64_t start = number * block_, stop = std::min(size_, start + block_);
    if (!alive_ || position_ > start || start - position_ > span_) {
      auto after = std::upper_bound(points_.begin(), points_.end(), start, [](int64_t at, const Point& p) { return at < p.out; });
      const Point& from = *std::prev(after);
      if ((!alive_ || position_ > start || from.out > position_) && !restart(from)) return false;
    }
    std::vector<uint8_t> skipped;
    while (position_ < start) {
      skipped.resize(size_t(std::min<int64_t>(start - position_, 64 << 10)));
      if (!pull(skipped.data(), skipped.size())) return false;
    }
    return pull(out, size_t(stop - start));
  }

  bool restart(const Point& p) {
    if (alive_) inflateEnd(&z_);
    z_ = {};
    alive_ = inflateInit2(&z_, -15) == Z_OK;
    if (!alive_) return false;
    read_ = p.in;
    if (p.bits) {
      uint8_t before;
      if (!packed_->read(p.in - 1, &before, 1)) return false;
      inflatePrime(&z_, p.bits, before >> (8 - p.bits));
    }
    if (!p.window.empty()) {
      uLongf length = kWindow;
      if (uncompress(window_.data(), &length, p.window.data(), uLong(p.window.size())) != Z_OK) return false;
      inflateSetDictionary(&z_, window_.data(), uInt(length));
    }
    position_ = p.out;
    return true;
  }

  // Exactly `length` bytes on, leaving check points on ground not walked before.
  bool pull(uint8_t* out, size_t length) {
    z_.next_out = out;
    z_.avail_out = uInt(length);
    while (z_.avail_out > 0) {
      if (z_.avail_in == 0) {
        const int64_t more = std::min<int64_t>(int64_t(in_.size()), packed_->size() - read_);
        if (more <= 0 || !packed_->read(read_, in_.data(), size_t(more))) return false;
        read_ += more;
        z_.next_in = in_.data();
        z_.avail_in = uInt(more);
      }
      const uInt before = z_.avail_out;
      const int status = inflate(&z_, Z_BLOCK);
      position_ += before - z_.avail_out;
      if (status == Z_STREAM_END) {
        if (z_.avail_out == 0) return true;
        alive_ = false;
        inflateEnd(&z_);
        return false;
      }
      if (status != Z_OK && status != Z_BUF_ERROR) {
        alive_ = false;
        inflateEnd(&z_);
        return false;
      }
      if ((z_.data_type & 128) && !(z_.data_type & 64) && position_ - points_.back().out >= span_) mark();
    }
    return true;
  }

  void mark() {
    Point p;
    p.out = position_;
    p.in = read_ - z_.avail_in;
    p.bits = z_.data_type & 7;
    uInt length = kWindow;
    if (inflateGetDictionary(&z_, window_.data(), &length) != Z_OK) return;
    uLongf packed = compressBound(length);
    p.window.resize(packed);
    if (compress2(p.window.data(), &packed, window_.data(), length, 1) != Z_OK) return;
    p.window.resize(packed);
    p.window.shrink_to_fit();
    points_.push_back(std::move(p));
    grown_ = true;
  }

  void save() {
    // (Two of the same zip may be closed at one time: each writes a file of its own.)
    static std::atomic<unsigned> number{0};
    const std::string part = saved_ + "." + std::to_string(number++) + ".part";
    FILE* f = std::fopen(part.c_str(), "wb");
    if (!f) return;
    const int64_t head[3] = {0x31505A52, size_, int64_t(points_.size())};
    bool good = std::fwrite(head, sizeof head, 1, f) == 1;
    for (const Point& p : points_) {
      const int64_t row[4] = {p.out, p.in, p.bits, int64_t(p.window.size())};
      good = good && std::fwrite(row, sizeof row, 1, f) == 1 && (p.window.empty() || std::fwrite(p.window.data(), p.window.size(), 1, f) == 1);
    }
    good = std::fclose(f) == 0 && good;
#ifdef _WIN32
    if (good) std::remove(saved_.c_str());
#endif
    if (!good || std::rename(part.c_str(), saved_.c_str()) != 0) std::remove(part.c_str());
    else tidyPoints(saved_);
  }

  bool load() {
    FILE* f = std::fopen(saved_.c_str(), "rb");
    if (!f) return false;
    int64_t head[3];
    std::vector<Point> points;
    bool good = std::fread(head, sizeof head, 1, f) == 1 && head[0] == 0x31505A52 && head[1] == size_ && head[2] > 0 && head[2] < 100000;
    for (int64_t i = 0; good && i < head[2]; ++i) {
      int64_t row[4];
      good = std::fread(row, sizeof row, 1, f) == 1 && row[3] >= 0 && row[3] < 65536;
      if (!good) break;
      Point p{row[0], row[1], int(row[2]), std::vector<uint8_t>(size_t(row[3]))};
      good = p.window.empty() || std::fread(p.window.data(), p.window.size(), 1, f) == 1;
      good = good && p.bits >= 0 && p.bits < 8 && p.in >= 0 && p.out >= 0 && (points.empty() ? p.out == 0 && p.in == 0 : p.out > points.back().out);
      points.push_back(std::move(p));
    }
    std::fclose(f);
    if (!good) {
      std::remove(saved_.c_str());
      return false;
    }
    points_ = std::move(points);
    std::error_code error;  // (used today: see tidyPoints)
    std::filesystem::last_write_time(saved_, std::filesystem::file_time_type::clock::now(), error);
    return true;
  }

  std::shared_ptr<Source> packed_;
  std::string saved_;
  int64_t span_;
  std::vector<uint8_t> in_, window_;
  std::vector<Point> points_;
  z_stream z_{};
  bool alive_ = false, grown_ = false, loaded_ = false;  // loaded_: the check points came from an earlier day's file
  int64_t read_ = 0, position_ = 0;
};

class MemorySource : public Source {
public:
  explicit MemorySource(std::vector<uint8_t> bytes) : bytes_(std::move(bytes)) {}
  int64_t size() const override { return int64_t(bytes_.size()); }
  bool read(int64_t offset, void* destination, size_t length) override {
    if (!liesIn(offset, length, size())) return false;
    std::memcpy(destination, bytes_.data() + offset, length);
    return true;
  }

private:
  std::vector<uint8_t> bytes_;
};

class ZipFiles : public Container {
public:
  ZipFiles(std::shared_ptr<Source> image, std::vector<ZipEntry> entries, std::string id, const char* format) : image_(std::move(image)), id_(std::move(id)), format_(format) {
    for (auto& e : entries) {
      files_.push_back({e.name, int64_t(entries_.size()), e.size});
      entries_.push_back(std::move(e));
    }
  }
  const char* format() const override { return format_; }
  const std::vector<Entry>& files() const override { return files_; }
  std::shared_ptr<Source> open(const Entry& entry) override {
    if (entry.offset < 0 || size_t(entry.offset) >= entries_.size()) return nullptr;
    return openZipEntry(image_, entries_[size_t(entry.offset)], id_);
  }

private:
  std::shared_ptr<Source> image_;
  std::vector<ZipEntry> entries_;
  std::vector<Entry> files_;
  std::string id_;
  const char* format_;
};

} // namespace

std::vector<uint8_t> inflated(Source& packed, int64_t at, int64_t size, size_t want) {
  if (size <= 0 || !liesIn(at, uint64_t(std::min<int64_t>(size, int64_t(want) + 4096)), packed.size())) return {};
  std::vector<uint8_t> in(size_t(std::min<int64_t>(size, int64_t(want) + 4096))), out(want);
  z_stream z{};
  if (want == 0 || !packed.read(at, in.data(), in.size()) || inflateInit2(&z, -15) != Z_OK) return {};
  z.next_in = in.data(), z.avail_in = uInt(in.size());
  z.next_out = out.data(), z.avail_out = uInt(out.size());
  inflate(&z, Z_SYNC_FLUSH);
  out.resize(out.size() - z.avail_out);
  inflateEnd(&z);
  return out;
}

std::shared_ptr<Source> openZipEntry(const std::shared_ptr<Source>& image, const ZipEntry& entry, const std::string& id) {
  uint8_t local[30];
  if (!image->read(entry.offset, local, sizeof local) || le32(local) != 0x04034B50u) return nullptr;
  auto packed = slice(image, entry.offset + 30 + le16(local + 26) + le16(local + 28), entry.packed);
  if (!packed) return nullptr;
  if (entry.method == 0) return packed;
  if (entry.method != 8 || entry.size <= 0) return nullptr;
  // A small one is simply unpacked.
  if (entry.size <= (40 << 20)) {
    if (entry.packed > entry.size + entry.size / 16 + 4096) return nullptr;  // (packing never makes a file that much bigger)
    std::vector<uint8_t> in(size_t(entry.packed)), out(size_t(entry.size));
    if (!packed->read(0, in.data(), in.size())) return nullptr;
    z_stream z{};
    if (inflateInit2(&z, -15) != Z_OK) return nullptr;
    z.next_in = in.data(), z.avail_in = uInt(in.size());
    z.next_out = out.data(), z.avail_out = uInt(out.size());
    const int status = inflate(&z, Z_FINISH);
    inflateEnd(&z);
    if (status != Z_STREAM_END) return nullptr;
    return std::make_shared<MemorySource>(std::move(out));
  }
  std::string saved;
  const std::string folder = cacheFolder();
  if (!folder.empty() && !id.empty()) {
    uint64_t hash = 1469598103934665603ull;
    auto add = [&](const void* data, size_t n) { for (size_t i = 0; i < n; ++i) hash = (hash ^ static_cast<const uint8_t*>(data)[i]) * 1099511628211ull; };
    add(entry.name.data(), entry.name.size()), add(&entry.crc, 4), add(&entry.size, 8), add(&entry.packed, 8), add(id.data(), id.size());
    char name[32];
    std::snprintf(name, sizeof name, "/%016llx.zpt", static_cast<unsigned long long>(hash));
    saved = folder + name;
  }
  return std::make_shared<DeflateSource>(std::move(packed), entry.size, std::move(saved));
}

std::unique_ptr<Container> openZipFiles(const std::shared_ptr<Source>& image, const std::string& id, const char* format) {
  std::vector<ZipEntry> entries;
  if (!zipEntries(*image, entries)) return nullptr;
  return std::make_unique<ZipFiles>(image, std::move(entries), id, format);
}

} // namespace gamemusic
