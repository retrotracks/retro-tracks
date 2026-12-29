#include <zlib.h>

#include <algorithm>
#include <cctype>
#include <tuple>
#include <cstring>
#include <map>
#include <mutex>
#include <set>

#include "internal.h"

namespace gamemusic {

namespace {

constexpr int64_t kSector = 2048;
constexpr int64_t kRawSector = 2352;

// Mode 1 / Mode 2 Form 1 user data out of raw 2352-byte sectors.
class CookedSource : public Source {
public:
  CookedSource(std::shared_ptr<Source> raw, int dataOffset)
      : raw_(std::move(raw)), dataOffset_(dataOffset), size_(raw_->size() / kRawSector * kSector) {}
  int64_t size() const override { return size_; }
  bool read(int64_t offset, void* destination, size_t length) override {
    if (!liesIn(offset, length, size_)) return false;
    auto* out = static_cast<uint8_t*>(destination);
    while (length > 0) {
      const int64_t sector = offset / kSector;
      const int64_t within = offset % kSector;
      const size_t take = size_t(std::min<int64_t>(int64_t(length), kSector - within));
      if (!raw_->read(sector * kRawSector + dataOffset_ + within, out, take)) return false;
      out += take;
      offset += int64_t(take);
      length -= take;
    }
    return true;
  }

private:
  std::shared_ptr<Source> raw_;
  int dataOffset_;
  int64_t size_;
};

class CsoSource : public Source {
public:
  CsoSource(std::shared_ptr<Source> image, int64_t size, uint32_t block, uint32_t align, std::vector<uint32_t> index)
      : image_(std::move(image)), size_(size), block_(block), align_(align), index_(std::move(index)) {}
  int64_t size() const override { return size_; }
  bool read(int64_t offset, void* destination, size_t length) override {
    if (!liesIn(offset, length, size_)) return false;
    std::lock_guard<std::mutex> lock(mutex_);
    auto* out = static_cast<uint8_t*>(destination);
    while (length > 0) {
      const int64_t number = offset / block_;
      if (!load(number)) return false;
      const int64_t within = offset % block_;
      const size_t take = size_t(std::min<int64_t>(int64_t(length), block_ - within));
      std::memcpy(out, cached_.data() + within, take);
      out += take;
      offset += int64_t(take);
      length -= take;
    }
    return true;
  }

private:
  bool load(int64_t number) {
    if (number == cachedNumber_) return true;
    if (number + 1 >= int64_t(index_.size())) return false;
    const bool plain = index_[number] & 0x80000000u;
    const int64_t start = int64_t(index_[number] & 0x7FFFFFFFu) << align_;
    const int64_t end = int64_t(index_[number + 1] & 0x7FFFFFFFu) << align_;
    if (end < start || end - start > int64_t(block_) * 2) return false;
    cachedNumber_ = -1;  // (until it is all there)
    packed_.resize(size_t(end - start));
    if (!image_->read(start, packed_.data(), packed_.size())) return false;
    cached_.assign(block_, 0);
    if (plain) {
      std::memcpy(cached_.data(), packed_.data(), std::min(packed_.size(), cached_.size()));
    } else {
      z_stream z{};
      if (inflateInit2(&z, -15) != Z_OK) return false;
      z.next_in = packed_.data();
      z.avail_in = uInt(packed_.size());
      z.next_out = cached_.data();
      z.avail_out = uInt(cached_.size());
      const int status = inflate(&z, Z_FINISH);
      inflateEnd(&z);
      if (status != Z_STREAM_END && status != Z_OK && status != Z_BUF_ERROR) return false;
    }
    cachedNumber_ = number;
    return true;
  }

  std::shared_ptr<Source> image_;
  int64_t size_;
  uint32_t block_;
  uint32_t align_;
  std::vector<uint32_t> index_;
  std::mutex mutex_;
  std::vector<uint8_t> packed_;
  std::vector<uint8_t> cached_;
  int64_t cachedNumber_ = -1;
};

// A file named .xa or .str that is nothing but plain data (EA's FIFA 2001 to 2005 keep their songs so): no sector of sound,
// no picture, in eight places looked at.
bool plainData(Source& image, int64_t start, int64_t sectors) {
  std::vector<uint8_t> block(size_t(kRawSector) * 32);
  bool any = false;
  for (int place = 0; place < 8; ++place) {
    const int64_t from = start + std::min(sectors * place / 8, std::max<int64_t>(0, sectors - 32)) * kRawSector;
    if (from + int64_t(block.size()) > image.size() || !image.read(from, block.data(), block.size())) continue;
    const int here = int(std::min<int64_t>(32, sectors));
    for (int i = 0; i < here; ++i) {
      const uint8_t* s = block.data() + size_t(i) * size_t(kRawSector);
      if (s[15] == 2 && (s[18] & 0x26)) return false;
      if (le32(s + 24) == 0x80010160 || le32(s + 24) == 0x00010160) return false;
      any = any || s[15] == 2;
    }
    if (sectors <= 32) break;
  }
  return any;
}

// A named callable keeps Clang from embedding the lambda's absolute source path in its debug type.
struct RawIsoOpener {
  struct Known { std::mutex lock; std::map<int64_t, bool> plain; };
  std::shared_ptr<Source> image;
  std::shared_ptr<Source> cooked;
  std::shared_ptr<Known> known = std::make_shared<Known>();

  std::shared_ptr<Source> operator()(const Entry& entry) const {
    std::string lower = entry.path;
    std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    const bool xa = lower.size() > 3 && (lower.compare(lower.size() - 3, 3, ".xa") == 0 ||
                                         lower.compare(lower.size() - 4, 4, ".str") == 0);
    if (!xa) return slice(cooked, entry.offset, entry.size);
    const int64_t sectors = (entry.size + kSector - 1) / kSector;
    const int64_t start = entry.offset / kSector * kRawSector;
    {
      std::lock_guard<std::mutex> guard(known->lock);
      auto it = known->plain.find(entry.offset);
      if (it == known->plain.end()) it = known->plain.emplace(entry.offset, plainData(*image, start, sectors)).first;
      if (it->second) return slice(cooked, entry.offset, entry.size);
    }
    return slice(image, start, std::min(sectors * kRawSector, image->size() - start));
  }
};

// What a raw file's sectors are: 'x' sound woven in (a stream), 's' a film with sound, 0 neither. Looked at in three places.
char streamKind(Source& image, int64_t start, int64_t sectors, bool& mixed) {
  std::vector<uint8_t> block(size_t(kRawSector) * 32);
  int sound = 0, film = 0, other = 0, all = 0;
  for (const int64_t at : {int64_t(0), sectors / 3, sectors * 2 / 3}) {
    const int64_t from = start + std::min(at, std::max<int64_t>(0, sectors - 32)) * kRawSector;
    if (from + int64_t(block.size()) > image.size() || !image.read(from, block.data(), block.size())) continue;
    for (size_t i = 0; i < 32; ++i) {
      const uint8_t* s = block.data() + i * size_t(kRawSector);
      if (s[15] != 2) continue;  // (mode 2 has a head of its own)
      sound += (s[18] & 0x24) == 0x24 && s[17] < 32;
      ++all, other += !(s[18] & 0x26) && le32(s + 24) != 0x80010160 && le32(s + 24) != 0x00010160;
      film += le32(s + 24) == 0x80010160 || le32(s + 24) == 0x00010160;
    }
  }
  mixed = other * 5 > all;  // (more than a fifth of it is plain data)
  return film >= 3 ? 's' : sound >= 3 ? 'x' : 0;
}

bool isPvd(const uint8_t* sector) { return sector[0] == 1 && std::memcmp(sector + 1, "CD001", 5) == 0; }

std::string isoName(const uint8_t* record) {
  std::string name(reinterpret_cast<const char*>(record + 33), record[32]);
  const size_t version = name.find(';');
  if (version != std::string::npos) name.resize(version);
  if (!name.empty() && name.back() == '.') name.pop_back();
  return name;
}

} // namespace

std::shared_ptr<Source> openCso(const std::shared_ptr<Source>& image) {
  uint8_t header[0x18];
  if (image->size() < 0x18 || !image->read(0, header, sizeof header) || std::memcmp(header, "CISO", 4) != 0) {
    return nullptr;
  }
  const int64_t size = int64_t(le64(header + 0x08));
  const uint32_t block = le32(header + 0x10);
  const uint32_t align = header[0x15];
  if (size <= 0 || block < 0x800 || block > (1u << 20) || align > 16) return nullptr;
  const int64_t blocks = (size + block - 1) / block;
  if (blocks > (64 << 20) || !liesIn(0x18, uint64_t(blocks + 1) * 4, image->size())) return nullptr;
  std::vector<uint8_t> raw(size_t(blocks + 1) * 4);
  if (!image->read(0x18, raw.data(), raw.size())) return nullptr;
  std::vector<uint32_t> index(size_t(blocks + 1));
  for (size_t i = 0; i < index.size(); ++i) index[i] = le32(raw.data() + i * 4);
  return std::make_shared<CsoSource>(image, size, block, align, std::move(index));
}

// ISO 9660 as PSP UMDs and PlayStation discs carry it. Raw-sector images keep XA streams whole: their
// Form 2 sectors hold 2324 bytes each and need the subheaders the cooked view would strip.
std::unique_ptr<Container> openIso9660(const std::shared_ptr<Source>& image) {
  if (!image) return nullptr;
  std::shared_ptr<Source> cooked;
  bool raw = false;
  uint8_t sector[kSector];
  if (image->size() > 17 * kSector && image->read(16 * kSector, sector, kSector) && isPvd(sector)) {
    cooked = image;
  } else {
    static const uint8_t sync[12] = {0, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0};
    uint8_t head[12];
    if (image->size() < 17 * kRawSector || !image->read(0, head, sizeof head) || std::memcmp(head, sync, 12) != 0) {
      return nullptr;
    }
    for (int offset : {24, 16}) {
      if (image->read(16 * kRawSector + offset, sector, kSector) && isPvd(sector)) {
        cooked = std::make_shared<CookedSource>(image, offset);
        raw = true;
        break;
      }
    }
    if (!cooked) return nullptr;
  }

  std::vector<Entry> files;
  std::vector<size_t> marked;  // files the disc marks as streams (sectors of two kinds, woven together)
  std::vector<std::tuple<uint32_t, uint32_t, std::string>> pending{{le32(sector + 156 + 2), le32(sector + 156 + 10), ""}};
  std::vector<uint8_t> dir;
  size_t guard = 0;
  // A two-layer DVD (PlayStation 2): the second layer may have a volume of its own, its descriptor right where the first
  // volume ends and its places counted from 16 sectors before that (Rock Band's MAIN_2.ARK on). Its files are added
  // once the first layer's are listed.
  int64_t base = 0;
  const uint32_t firstLayer = le32(sector + 80);
  uint8_t second[kSector];
  const bool twoLayers = !raw && firstLayer > 16 && image->size() > (int64_t(firstLayer) + 1) * kSector &&
                         image->read(int64_t(firstLayer) * kSector, second, kSector) && isPvd(second);
  bool onSecond = false;
  std::set<std::string> listed;
  std::set<int64_t> opened;  // (each folder once: in a damaged list one may hold itself)
  while ((!pending.empty() || (twoLayers && !onSecond)) && guard++ < 20000) {
    if (pending.empty()) {
      onSecond = true, base = (int64_t(firstLayer) - 16) * kSector;
      for (const Entry& e : files) listed.insert(e.path);
      pending.emplace_back(le32(second + 156 + 2), le32(second + 156 + 10), "");
      continue;
    }
    const auto [lba, size, prefix] = pending.back();
    pending.pop_back();
    if (size == 0 || size > (16u << 20) || !opened.insert(base + int64_t(lba) * kSector).second ||
        !cooked->read(base + int64_t(lba) * kSector, (dir.resize(size), dir.data()), size)) {
      continue;
    }
    for (uint32_t at = 0; at < size;) {
      const uint8_t length = dir[at];
      if (length == 0) {
        at = (at / kSector + 1) * kSector;
        continue;
      }
      if (at + length > size || length < 34) break;
      const uint8_t* record = dir.data() + at;
      if (33u + record[32] > length) break;
      at += length;
      if (record[32] == 1 && (record[33] == 0 || record[33] == 1)) continue;
      const std::string name = isoName(record);
      const uint32_t extent = le32(record + 2);
      const uint32_t bytes = le32(record + 10);
      if (record[25] & 2) {
        pending.emplace_back(extent, bytes, prefix + name + "/");
      } else if (!onSecond || !listed.count(prefix + name)) {
        files.push_back({prefix + name, base + int64_t(extent) * kSector, bytes});
        const size_t extra = 33 + size_t(record[32]) + (record[32] % 2 == 0);
        if (raw && extra + 8 <= length && record[extra + 6] == 'X' && record[extra + 7] == 'A' && record[extra + 4] & 0x30 && bytes >= 64 * kSector) marked.push_back(files.size() - 1);
      }
    }
  }
  if (!raw) return std::make_unique<ListedContainer>("ISO 9660", image, std::move(files));
  // A PlayStation game may call its streams as it likes (Symphony of the Night's XA_STR1, Tekken 3's TEKKEN3.XAS, Gran
  // Turismo's MUSIC.DAT): such a file is listed once more, as a file inside itself, with a name that says what it is
  // (".MIX.XA" when it holds plain data as well: that is still looked through).
  for (const size_t i : marked) {
    const Entry file = files[i];
    std::string stem = file.path.substr(file.path.rfind('/') + 1), kind;
    if (const size_t dot = stem.rfind('.'); dot != std::string::npos) kind = stem.substr(dot), stem.resize(dot);
    std::transform(kind.begin(), kind.end(), kind.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    if (kind == ".xa" || kind == ".str") continue;
    bool mixed = false;
    const char what = streamKind(*image, file.offset / kSector * kRawSector, file.size / kSector, mixed);
    if (what) files.push_back({file.path + "/" + stem + (mixed ? ".MIX" : "") + (what == 's' ? ".STR" : ".XA"), file.offset, file.size});
  }
  return std::make_unique<ListedContainer>("ISO 9660 (raw)", image, std::move(files), RawIsoOpener{image, cooked}, cooked);
}

// A CD-i file as raw 2352-byte sectors: its sound lies in Form 2 sectors, which the plain view leaves out.
struct CdiOpener {
  std::shared_ptr<Source> image;
  std::shared_ptr<Source> operator()(const Entry& entry) const {
    const int64_t sectors = (entry.size + kSector - 1) / kSector;
    const int64_t start = entry.offset / kSector * kRawSector;
    if (start >= image->size()) return nullptr;
    return slice(image, start, std::min(sectors * kRawSector, image->size() - start));
  }
};

// The CD-i's own disc layout (Green Book): a disc label in sector 16 ("CD-I "), a path table naming every directory,
// directory records much like ISO 9660 ones with big-endian numbers only, and a directory bit in the attributes after
// the name. Raw sectors only: the music is in sound sectors (as XA on the PlayStation, which came from it).
std::unique_ptr<Container> openCdi(const std::shared_ptr<Source>& image) {
  auto be32 = [](const uint8_t* b) { return uint32_t(b[0]) << 24 | uint32_t(b[1]) << 16 | uint32_t(b[2]) << 8 | b[3]; };
  auto be16 = [](const uint8_t* b) { return uint32_t(b[0]) << 8 | b[1]; };
  static const uint8_t sync[12] = {0, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0};
  uint8_t head[12], label[kSector];
  if (image->size() < 17 * kRawSector || !image->read(0, head, sizeof head) || std::memcmp(head, sync, 12) != 0) return nullptr;
  if (!image->read(16 * kRawSector + 24, label, kSector) || std::memcmp(label, "\x01" "CD-I \x01", 7) != 0) return nullptr;
  auto cooked = std::make_shared<CookedSource>(image, 24);
  if (be16(label + 130) != kSector) return nullptr;
  const uint32_t tableSize = be32(label + 136), tableAt = be32(label + 148);
  if (tableSize == 0 || tableSize > (1u << 20)) return nullptr;
  std::vector<uint8_t> table(tableSize);
  if (!cooked->read(int64_t(tableAt) * kSector, table.data(), table.size())) return nullptr;
  // Each directory: where it starts and its full path; a parent always comes before its children.
  std::vector<std::pair<uint32_t, std::string>> dirs;
  for (size_t at = 0; at + 8 <= table.size() && dirs.size() < 65536;) {
    const uint8_t n = table[at];
    if (n == 0 || at + 8 + n > table.size()) break;
    const uint32_t where = be32(&table[at + 2]), parent = be16(&table[at + 6]);
    std::string name(reinterpret_cast<const char*>(&table[at + 8]), n);
    if (dirs.empty()) name.clear();
    else if (parent == 0 || parent > dirs.size()) break;
    else name = dirs[parent - 1].second + name + "/";
    dirs.emplace_back(where, std::move(name));
    at += 8 + n + (n & 1);
  }
  std::vector<Entry> files;
  std::vector<uint8_t> dir;
  for (const auto& [where, prefix] : dirs) {
    uint8_t first[kSector];
    if (!cooked->read(int64_t(where) * kSector, first, kSector) || first[0] < 34) continue;
    const uint32_t size = std::min<uint32_t>(be32(first + 14), 4u << 20);
    if (size == 0 || !cooked->read(int64_t(where) * kSector, (dir.resize(size), dir.data()), size)) continue;
    for (uint32_t at = 0; at < size && files.size() < 200000;) {
      const uint8_t length = dir[at];
      if (length == 0) {
        at = (at / kSector + 1) * kSector;
        continue;
      }
      if (at + length > size || length < 34) break;
      const uint8_t* r = dir.data() + at;
      at += length;
      const uint8_t n = r[32];
      if (n == 0 || 33u + n > length || (n == 1 && r[33] <= 1)) continue;
      const uint32_t tail = 33 + n + ((33 + n) & 1);
      const bool folder = tail + 6 <= length && (be16(r + tail + 4) & 0x8000);
      if (folder) continue;  // listed in the path table
      const uint32_t bytes = be32(r + 14);
      if (bytes > 0) files.push_back({prefix + std::string(reinterpret_cast<const char*>(r + 33), n), int64_t(be32(r + 6)) * kSector, bytes});
    }
  }
  if (files.empty()) return nullptr;
  return std::make_unique<ListedContainer>("CD-i", image, std::move(files), CdiOpener{image}, cooked);
}

// The 3DO's own disc layout ("Opera"): a volume label in block 0, then directories of blocks holding 72-byte entries,
// every number big-endian. Each file lies at the first of its copies ("avatars").
std::unique_ptr<Container> openOpera(const std::shared_ptr<Source>& image) {
  auto isLabel = [](const uint8_t* b) { return b[0] == 1 && std::memcmp(b + 1, "\x5A\x5A\x5A\x5A\x5A", 5) == 0 && b[6] == 1; };
  auto be = [](const uint8_t* b) { return uint32_t(b[0]) << 24 | uint32_t(b[1]) << 16 | uint32_t(b[2]) << 8 | b[3]; };
  std::shared_ptr<Source> cooked;
  uint8_t label[0x84];
  bool raw = false;
  if (image->size() > 0x84 && image->read(0, label, sizeof label) && isLabel(label)) {
    cooked = image;
  } else {
    static const uint8_t sync[12] = {0, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0};
    uint8_t head[12];
    if (image->size() < kRawSector * 2 || !image->read(0, head, sizeof head) || std::memcmp(head, sync, 12) != 0) return nullptr;
    for (int offset : {16, 24}) {
      if (image->read(offset, label, sizeof label) && isLabel(label)) {
        cooked = std::make_shared<CookedSource>(image, offset);
        raw = true;
        break;
      }
    }
    if (!cooked) return nullptr;
  }
  const uint32_t block = be(label + 0x4C);
  if (block != kSector) return nullptr;
  std::vector<Entry> files;
  // (first block, blocks, path) of each directory still to read.
  std::vector<std::tuple<uint32_t, uint32_t, std::string>> pending{{be(label + 0x64), be(label + 0x58), ""}};
  std::vector<uint8_t> dir(kSector);
  size_t guard = 0;
  while (!pending.empty() && guard++ < 20000 && files.size() < 200000) {
    const auto [first, blocks, prefix] = pending.back();
    pending.pop_back();
    if (blocks == 0 || blocks > 4096) continue;
    for (uint32_t i = 0; i < blocks; ++i) {
      if (!cooked->read((int64_t(first) + i) * kSector, dir.data(), kSector)) break;
      const uint32_t end = std::min<uint32_t>(be(dir.data() + 0x0C), kSector);
      for (uint32_t at = be(dir.data() + 0x10); at >= 0x14 && at + 0x48 <= end;) {
        const uint8_t* e = dir.data() + at;
        const uint32_t flags = be(e), bytes = be(e + 0x10), length = be(e + 0x14), copies = be(e + 0x40) + 1;
        if (copies > 64 || at + 0x44 + copies * 4 > kSector) break;
        const uint32_t where = be(e + 0x44);
        std::string name(reinterpret_cast<const char*>(e + 0x20), 32);
        name.resize(std::strlen(name.c_str()));
        const bool folder = (flags & 0xFF) == 7 || std::memcmp(e + 8, "*dir", 4) == 0;
        if (!name.empty() && name.find('/') == std::string::npos) {
          if (folder) pending.emplace_back(where, length, prefix + name + "/");
          else if (bytes > 0) files.push_back({prefix + name, int64_t(where) * kSector, bytes});
        }
        at += 0x44 + copies * 4;
        if (flags & 0xC0000000u) break;  // the last entry of this block, or of the directory
      }
    }
  }
  if (files.empty()) return nullptr;
  if (!raw) return std::make_unique<ListedContainer>("3DO Opera", image, std::move(files));
  return std::make_unique<ListedContainer>("3DO Opera (raw)", image, std::move(files), RawIsoOpener{image, cooked}, cooked);
}

} // namespace gamemusic
