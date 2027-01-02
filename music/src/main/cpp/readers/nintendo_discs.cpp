// GameCube and Wii discs as Dolphin and USB loaders keep them: WBFS, CISO, GCZ, WIA and RVZ.
// Written from Dolphin's WiaAndRvz.md description of the formats.
#include "readers.h"

#include <zlib.h>
#include <zstd.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <map>

extern "C" {
#include "LzmaDec.h"
#include "Lzma2Dec.h"
}

namespace gamemusic {

namespace {

constexpr int64_t kWiiDisc = 143432LL * 2 * 0x8000;  // a dual-layer Wii disc

class WbfsSource : public Source {
public:
  WbfsSource(std::shared_ptr<Source> image, int shift, std::vector<uint16_t> table)
      : image_(std::move(image)), shift_(shift), table_(std::move(table)) {
    size_t last = table_.size();
    while (last > 0 && table_[last - 1] == 0) --last;
    size_ = int64_t(last) << shift_;
  }
  int64_t size() const override { return size_; }
  bool read(int64_t offset, void* destination, size_t length) override {
    if (!liesIn(offset, length, size_)) return false;
    auto* out = static_cast<uint8_t*>(destination);
    const int64_t block = int64_t(1) << shift_;
    while (length > 0) {
      const int64_t within = offset & (block - 1);
      const size_t take = size_t(std::min<int64_t>(int64_t(length), block - within));
      const uint16_t at = table_[size_t(offset >> shift_)];
      if (at == 0) std::memset(out, 0, take);
      else if (!image_->read((int64_t(at) << shift_) + within, out, take)) return false;
      out += take;
      offset += int64_t(take);
      length -= take;
    }
    return true;
  }

private:
  std::shared_ptr<Source> image_;
  int shift_;
  std::vector<uint16_t> table_;
  int64_t size_;
};

std::shared_ptr<Source> openWbfs(const std::shared_ptr<Source>& image) {
  uint8_t head[16];
  if (!image->read(0, head, sizeof head) || std::memcmp(head, "WBFS", 4) != 0) return nullptr;
  const int sector = head[8], shift = head[9];
  if (sector < 9 || sector > 12 || shift < 15 || shift > 28) return nullptr;
  const size_t blocks = size_t((kWiiDisc + (int64_t(1) << shift) - 1) >> shift);
  std::vector<uint8_t> raw(blocks * 2);
  if (!image->read((int64_t(1) << sector) + 0x100, raw.data(), raw.size())) return nullptr;
  std::vector<uint16_t> table(blocks);
  for (size_t i = 0; i < blocks; ++i) table[i] = be16(raw.data() + i * 2);
  auto disc = std::make_shared<WbfsSource>(image, shift, std::move(table));
  return disc->size() > 0 ? disc : nullptr;
}

// GameCube's CISO: one byte a block says whether it is there. PSP's CSO uses the same four letters.
std::shared_ptr<Source> openCiso(const std::shared_ptr<Source>& image) {
  std::vector<uint8_t> head(0x8000);
  if (!image->read(0, head.data(), head.size()) || std::memcmp(head.data(), "CISO", 4) != 0) return nullptr;
  const uint32_t block = le32(head.data() + 4);
  if (block < 0x8000 || (block & (block - 1)) != 0 || head[8] != 1) return nullptr;
  int shift = 0;
  while ((1u << shift) < block) ++shift;
  class Ciso : public Source {
  public:
    Ciso(std::shared_ptr<Source> image, int shift, const uint8_t* map, size_t count) : image_(std::move(image)), shift_(shift) {
      int64_t at = 0x8000;
      for (size_t i = 0; i < count; ++i) {
        where_.push_back(map[i] ? at : -1);
        if (map[i]) at += int64_t(1) << shift, size_ = int64_t(i + 1) << shift;
      }
    }
    int64_t size() const override { return size_; }
    bool read(int64_t offset, void* destination, size_t length) override {
      if (!liesIn(offset, length, size_)) return false;
      auto* out = static_cast<uint8_t*>(destination);
      const int64_t block = int64_t(1) << shift_;
      while (length > 0) {
        const int64_t within = offset & (block - 1);
        const size_t take = size_t(std::min<int64_t>(int64_t(length), block - within));
        const int64_t at = where_[size_t(offset >> shift_)];
        if (at < 0) {
          std::memset(out, 0, take);
        } else {
          // The last block may be cut short where the disc ended.
          const int64_t there = std::clamp<int64_t>(image_->size() - at - within, 0, int64_t(take));
          std::memset(out, 0, take);
          if (there > 0 && !image_->read(at + within, out, size_t(there))) return false;
        }
        out += take;
        offset += int64_t(take);
        length -= take;
      }
      return true;
    }

  private:
    std::shared_ptr<Source> image_;
    int shift_;
    std::vector<int64_t> where_;
    int64_t size_ = 0;
  };
  return std::make_shared<Ciso>(image, shift, head.data() + 8, 0x8000 - 8);
}

class GczSource : public BlockSource {
public:
  GczSource(std::shared_ptr<Source> image, int64_t size, uint32_t block, int64_t data, std::vector<uint64_t> where, int64_t packed)
      : BlockSource(size, block, 16), image_(std::move(image)), data_(data), where_(std::move(where)), packed_(packed) {}

protected:
  bool load(int64_t number, uint8_t* out) override {
    if (number < 0 || size_t(number) >= where_.size()) return false;
    const uint64_t entry = where_[size_t(number)];
    const int64_t start = int64_t(entry & ~(1ull << 63));
    const int64_t next = size_t(number) + 1 < where_.size() ? int64_t(where_[size_t(number) + 1] & ~(1ull << 63)) : packed_;
    if (next < start || next - start > int64_t(block_) * 2) return false;
    if (entry >> 63) return image_->read(data_ + start, out, size_t(std::min<int64_t>(next - start, block_)));
    std::vector<uint8_t> raw(size_t(next - start));
    if (!image_->read(data_ + start, raw.data(), raw.size())) return false;
    uLongf length = block_;
    const int status = uncompress(out, &length, raw.data(), uLong(raw.size()));
    return status == Z_OK || status == Z_BUF_ERROR;
  }

private:
  std::shared_ptr<Source> image_;
  int64_t data_;
  std::vector<uint64_t> where_;
  int64_t packed_;
};

std::shared_ptr<Source> openGcz(const std::shared_ptr<Source>& image) {
  uint8_t head[32];
  if (!image->read(0, head, sizeof head) || le32(head) != 0xB10BC001u) return nullptr;
  const int64_t packed = int64_t(le64(head + 8)), size = int64_t(le64(head + 16));
  const uint32_t block = le32(head + 24), count = le32(head + 28);
  if (size <= 0 || block < 0x1000 || block > (16u << 20) || count == 0 || count > (64u << 20) || !liesIn(32, uint64_t(count) * 12, image->size())) return nullptr;
  std::vector<uint8_t> raw(size_t(count) * 8);
  if (!image->read(32, raw.data(), raw.size())) return nullptr;
  std::vector<uint64_t> where(count);
  for (size_t i = 0; i < count; ++i) where[i] = le64(raw.data() + i * 8);
  return std::make_shared<GczSource>(image, size, block, 32 + int64_t(count) * 12, std::move(where), packed);
}

// --- WIA / RVZ ---

void* lzmaAlloc(ISzAllocPtr, size_t size) { return std::malloc(size); }
void lzmaFree(ISzAllocPtr, void* at) { std::free(at); }
const ISzAlloc kAlloc = {lzmaAlloc, lzmaFree};

struct Group {
  int64_t offset = 0;
  uint32_t size = 0;
  bool packed = false;   // with the file's own compression
  uint32_t rvz = 0;      // size before the filler was taken out, 0 = none was
};

struct Wia {
  std::shared_ptr<Source> image;
  int method = 0;
  uint32_t chunk = 0;
  uint8_t property[7] = {};
  int properties = 0;
  std::vector<Group> groups;

  // `most` is how much the bytes can grow to.
  bool unpack(const uint8_t* in, size_t length, std::vector<uint8_t>& out, size_t most) const {
    out.resize(most);
    if (method == 5) {
      ZSTD_DCtx* context = ZSTD_createDCtx();
      ZSTD_inBuffer from{in, length, 0};
      ZSTD_outBuffer to{out.data(), out.size(), 0};
      size_t status = 1;
      while (from.pos < from.size && to.pos < to.size) {
        status = ZSTD_decompressStream(context, &to, &from);
        if (ZSTD_isError(status) || status == 0) break;
      }
      ZSTD_freeDCtx(context);
      if (ZSTD_isError(status)) return false;
      out.resize(to.pos);
      return true;
    }
    if (method == 3) {
      SizeT to = most, from = length;
      ELzmaStatus status;
      if (LzmaDecode(out.data(), &to, in, &from, property, unsigned(properties), LZMA_FINISH_ANY, &status, &kAlloc) != SZ_OK) return false;
      out.resize(to);
      return true;
    }
    if (method == 4) {
      SizeT to = most, from = length;
      ELzmaStatus status;
      if (Lzma2Decode(out.data(), &to, in, &from, property[0], LZMA_FINISH_ANY, &status, &kAlloc) != SZ_OK) return false;
      out.resize(to);
      return true;
    }
    return false;
  }

  // A group's bytes: after the hash exceptions for a partition's groups, whole for the rest.
  bool group(size_t number, bool partition, uint8_t* out, size_t length) const {
    std::memset(out, 0, length);
    if (number >= groups.size()) return false;
    const Group& g = groups[number];
    if (g.size == 0) return true;
    // (No group is bigger than its chunk, but for the lists in front and the marks between the filler.)
    if (!liesIn(g.offset, g.size, image->size()) || g.rvz > uint64_t(chunk) * 2 + (1u << 20)) return false;
    std::vector<uint8_t> raw(g.size), open;
    if (!image->read(g.offset, raw.data(), raw.size())) return false;
    const std::vector<uint8_t>* data = &raw;
    const size_t lists = partition ? std::max<size_t>(1, chunk / 0x200000) : 0;
    if (g.packed) {
      const size_t most = (g.rvz ? g.rvz : length) + lists * (2 + 3328 * 22) + 64;
      if (!unpack(raw.data(), raw.size(), open, most)) return false;
      data = &open;
    }
    size_t at = 0;
    for (size_t i = 0; i < lists; ++i) {
      if (at + 2 > data->size()) return false;
      at += 2 + size_t(be16(data->data() + at)) * 22;
    }
    if (lists && !g.packed) at = (at + 3) & ~size_t(3);
    if (at > data->size()) return false;
    if (g.rvz == 0) {
      std::memcpy(out, data->data() + at, std::min(length, data->size() - at));
      return true;
    }
    // The filler between files comes from a generator; nothing reads it, so it stays zero here.
    size_t to = 0;
    while (at + 4 <= data->size() && to < length) {
      const uint32_t size = be32(data->data() + at);
      at += 4;
      const size_t bytes = size & 0x7FFFFFFF;
      if (size >> 31) {
        at += 68;
      } else {
        if (at + bytes > data->size()) return false;
        std::memcpy(out + to, data->data() + at, std::min(bytes, length - to));
        at += bytes;
      }
      to += bytes;
    }
    return true;
  }
};

// Stretches of the disc, each made of whole chunks.
class WiaDisc : public BlockSource {
public:
  struct Stretch {
    int64_t start, size;
    uint32_t group, groups;
  };
  WiaDisc(std::shared_ptr<Wia> wia, int64_t size, std::vector<Stretch> raw, const uint8_t* head)
      : BlockSource(size, 0x8000, 4), wia_(std::move(wia)), raw_(std::move(raw)) { std::memcpy(head_, head, sizeof head_); }

protected:
  bool load(int64_t number, uint8_t* out) override {
    const int64_t start = number * block_;
    for (const Stretch& s : raw_) {
      if (start < s.start || start >= s.start + s.size) continue;
      const int64_t in = (start - s.start) / wia_->chunk;
      if (in >= s.groups) return false;
      const int64_t chunkStart = s.start + in * wia_->chunk;
      if (chunkStart != held_) {
        held_ = -1;
        chunk_.resize(wia_->chunk);
        const size_t length = size_t(std::min<int64_t>(wia_->chunk, s.start + s.size - chunkStart));
        if (!wia_->group(size_t(s.group + in), false, chunk_.data(), length)) return false;
        held_ = chunkStart;
      }
      const size_t within = size_t(start - chunkStart);
      std::memcpy(out, chunk_.data() + within, std::min<size_t>(block_, chunk_.size() - within));
      break;
    }
    if (number == 0) std::memcpy(out, head_, sizeof head_);
    return true;
  }

private:
  std::shared_ptr<Wia> wia_;
  std::vector<Stretch> raw_;
  uint8_t head_[0x80];
  std::vector<uint8_t> chunk_;
  int64_t held_ = -1;
};

// A partition without its hashes: 0x7C00 of every 0x8000 bytes.
class WiaPartition : public BlockSource {
public:
  struct Part {
    int64_t start, size;  // in the decrypted data
    uint32_t group, groups;
  };
  WiaPartition(std::shared_ptr<Wia> wia, int64_t size, std::vector<Part> parts)
      : BlockSource(size, 0x7C00, 4), wia_(std::move(wia)), parts_(std::move(parts)) {}

protected:
  bool load(int64_t number, uint8_t* out) override {
    const int64_t start = number * block_;
    const int64_t chunk = int64_t(wia_->chunk) / 0x8000 * 0x7C00;
    for (const Part& p : parts_) {
      if (start < p.start || start >= p.start + p.size) continue;
      const int64_t in = (start - p.start) / chunk;
      if (in >= p.groups) return false;
      const int64_t chunkStart = p.start + in * chunk;
      if (chunkStart != held_) {
        held_ = -1;
        chunk_.resize(size_t(chunk));
        const size_t length = size_t(std::min<int64_t>(chunk, p.start + p.size - chunkStart));
        if (!wia_->group(size_t(p.group + in), true, chunk_.data(), length)) return false;
        held_ = chunkStart;
      }
      const size_t within = size_t(start - chunkStart);
      std::memcpy(out, chunk_.data() + within, std::min<size_t>(block_, chunk_.size() - within));
      break;
    }
    return true;
  }

private:
  std::shared_ptr<Wia> wia_;
  std::vector<Part> parts_;
  std::vector<uint8_t> chunk_;
  int64_t held_ = -1;
};

} // namespace

std::shared_ptr<Source> openNintendoPacked(const std::shared_ptr<Source>& image) {
  if (image->size() < 0x10000) return nullptr;
  if (auto disc = openWbfs(image)) return disc;
  if (auto disc = openCiso(image)) return disc;
  return openGcz(image);
}

std::unique_ptr<Container> openWia(const std::shared_ptr<Source>& image) {
  uint8_t head[0x48], disc[0xDC] = {};
  if (image->size() < 0x200 || !image->read(0, head, sizeof head)) return nullptr;
  const bool rvz = std::memcmp(head, "RVZ\x01", 4) == 0;
  if (!rvz && std::memcmp(head, "WIA\x01", 4) != 0) return nullptr;
  const uint32_t discBytes = be32(head + 12);
  if (!image->read(0x48, disc, std::min<size_t>(discBytes, sizeof disc))) return nullptr;
  const int64_t isoSize = int64_t(be64(head + 0x24));

  auto wia = std::make_shared<Wia>();
  wia->image = image;
  wia->method = int(be32(disc + 4));
  wia->chunk = be32(disc + 12);
  if (wia->chunk < 0x8000 || wia->chunk > (64u << 20)) return nullptr;
  if (wia->method != 0 && wia->method != 3 && wia->method != 4 && wia->method != 5) return nullptr;
  const uint8_t* dhead = disc + 0x10;
  const uint32_t partitions = be32(disc + 0x90), partSize = be32(disc + 0x94);
  const int64_t partAt = int64_t(be64(disc + 0x98));
  const uint32_t rawCount = be32(disc + 0xB4);
  const int64_t rawAt = int64_t(be64(disc + 0xB8));
  const uint32_t rawPacked = be32(disc + 0xC0);
  const uint32_t groupCount = be32(disc + 0xC4);
  const int64_t groupAt = int64_t(be64(disc + 0xC8));
  const uint32_t groupPacked = be32(disc + 0xD0);
  wia->properties = std::min<int>(disc[0xD4], 7);
  std::memcpy(wia->property, disc + 0xD5, 7);
  if (rawCount > 100000 || groupCount > 2000000 || partitions > 256 || partSize > 1024) return nullptr;

  auto table = [&](int64_t at, uint32_t packed, size_t size, std::vector<uint8_t>& out) {
    if (!liesIn(at, packed, image->size())) return false;
    std::vector<uint8_t> raw(packed);
    if (!image->read(at, raw.data(), raw.size())) return false;
    if (wia->method == 0) out = std::move(raw);
    else if (!wia->unpack(raw.data(), raw.size(), out, size)) return false;
    return out.size() >= size;
  };
  const size_t groupBytes = rvz ? 12 : 8;
  std::vector<uint8_t> raws, groups;
  if (!table(rawAt, rawPacked, size_t(rawCount) * 24, raws) || !table(groupAt, groupPacked, size_t(groupCount) * groupBytes, groups)) return nullptr;
  wia->groups.resize(groupCount);
  for (size_t i = 0; i < groupCount; ++i) {
    const uint8_t* g = groups.data() + i * groupBytes;
    const uint32_t size = be32(g + 4);
    wia->groups[i] = {int64_t(be32(g)) * 4, rvz ? size & 0x7FFFFFFF : size, rvz ? (size >> 31) != 0 : wia->method != 0, rvz ? be32(g + 8) : 0};
  }

  if (be32(dhead + 0x18) == 0x5D1C9EA3u) {
    // A Wii disc: the game partition is the one with the most data.
    std::shared_ptr<WiaPartition> best;
    std::vector<std::shared_ptr<Source>> all;
    for (uint32_t i = 0; i < partitions; ++i) {
      uint8_t part[0x30] = {};
      if (!image->read(partAt + int64_t(i) * partSize, part, std::min<size_t>(partSize, sizeof part))) return nullptr;
      std::vector<WiaPartition::Part> parts;
      const uint32_t first = be32(part + 16);
      int64_t size = 0;
      for (int k = 0; k < 2; ++k) {
        const uint8_t* d = part + 16 + k * 16;
        const uint32_t sectors = be32(d + 4);
        if (sectors == 0) continue;
        const int64_t start = int64_t(be32(d) - first) * 0x7C00;
        parts.push_back({start, int64_t(sectors) * 0x7C00, be32(d + 8), be32(d + 12)});
        size = std::max(size, start + int64_t(sectors) * 0x7C00);
      }
      if (size <= 0) continue;
      auto part_ = std::make_shared<WiaPartition>(wia, size, std::move(parts));
      if (!best || size > best->size()) best = part_;
      all.push_back(std::move(part_));
    }
    std::erase(all, std::shared_ptr<Source>(best));
    return best ? wiiFiles(best, std::move(all)) : nullptr;
  }
  std::vector<WiaDisc::Stretch> stretches;
  for (uint32_t i = 0; i < rawCount; ++i) {
    const uint8_t* r = raws.data() + size_t(i) * 24;
    int64_t start = int64_t(be64(r)), size = int64_t(be64(r + 8));
    const int64_t skew = start % 0x8000;
    stretches.push_back({start - skew, size + skew, be32(r + 16), be32(r + 20)});
  }
  return openGameCube(std::make_shared<WiaDisc>(wia, isoSize, std::move(stretches), dhead));
}

// GameCube games' own kinds of sound file, which vgmstream does not know.
namespace {

// "SD_GAMEOPEN" -> "Gameopen": a name from a game's C header, made readable.
std::string labelTitle(std::string label) {
  for (const char* front : {"SD_", "BGM_", "STR_"}) {
    if (label.rfind(front, 0) == 0) label = label.substr(std::strlen(front));
  }
  label = lowerCase(label);
  std::replace(label.begin(), label.end(), '_', ' ');
  if (!label.empty()) label[0] = char(std::toupper(static_cast<unsigned char>(label[0])));
  return label;
}

// "#define SD_SELECT 0x3000": the names a header file gives numbers (the low 12 bits are the number).
std::map<int, std::string> headerLabels(Container& disc, const std::string& path) {
  std::map<int, std::string> labels;
  const Entry* e = disc.find(path);
  auto file = e && e->size < (1 << 20) ? disc.open(*e) : nullptr;
  if (!file) return labels;
  std::string text(size_t(file->size()), '\0');
  if (!file->read(0, text.data(), text.size())) return labels;
  for (size_t at = text.find("#define"); at != std::string::npos; at = text.find("#define", at + 7)) {
    char name[64];
    unsigned value = 0;
    if (std::sscanf(text.c_str() + at, "#define %63s 0x%x", name, &value) == 2 && value >= 0x1000) labels.emplace(int(value & 0xFFF), name);
  }
  return labels;
}

int64_t dspSamples(int64_t nibbles) { return nibbles / 16 * 14 + std::max<int64_t>(0, nibbles % 16 - 2); }

// Konami (Disney Sports, Evolution Skateboarding and Snowboarding, ISS 2 and 3, TMNT 2, WTA Tour Tennis):
// strbgm.bin is the songs one after the other, each a 2 KB head and its sound. The head: the sound's size, its rate, a
// volume, whether it loops and from which byte; at 0x80 and 0xC0 each channel's DSP head without its first 12 bytes
// (loop flag, format, loop start and end in nibbles, 2, the 16 coefficients). The two channels take turns every 256
// bytes. strbgmcall.h beside it names the songs.
bool konamiStrbgm(Container& disc, const Entry& entry, std::vector<Track>& tracks) {
  auto file = disc.open(entry);
  if (!file) return false;
  const size_t slash = entry.path.find_last_of('/');
  const std::string folder = slash == std::string::npos ? "" : entry.path.substr(0, slash + 1);
  std::map<int, std::string> labels = headerLabels(disc, folder + "strbgmcall.h");
  int number = 0;
  size_t found = 0;
  for (int64_t at = 0; at + 0x800 <= file->size(); ++number) {
    uint8_t head[0x100];
    if (!file->read(at, head, sizeof head)) break;
    const int64_t size = be32(head);
    const int rate = int(be32(head + 4));
    if (size <= 0 || at + 0x800 + size > file->size() || rate < 8000 || rate > 48000 || be32(head + 0x8C) != 2) break;
    const int channels = be32(head + 0xCC) == 2 ? 2 : 1;
    RawSound s;
    s.codec = 'd', s.offset = at + 0x800, s.size = size, s.rate = rate, s.channels = channels, s.block = channels > 1 ? 0x100 : 0;
    s.coefAt = at + 0x90, s.coefStep = 0x40;
    s.count = dspSamples(be32(head + 0x88)) + 1;
    if (be16(head + 0x80)) s.loopStart = dspSamples(be32(head + 0x84)), s.loopEnd = s.count;
    const auto label = labels.find(number);
    Track t = rawTrack(entry.path, s, label != labels.end() ? labelTitle(label->second) : "Song " + std::to_string(number + 1));
    t.about = "bgm/" + t.title;
    tracks.push_back(std::move(t));
    ++found;
    at = (at + 0x800 + size + 0x7FF) / 0x800 * 0x800;
  }
  return found > 0;
}

// A Nintendo DSP head (0x60 bytes, high byte first) that makes sense: samples, nibbles, rate, format 0, address 2.
bool dspHead(const uint8_t* h) {
  const uint32_t samples = be32(h), nibbles = be32(h + 4), rate = be32(h + 8);
  return samples > 0 && nibbles > samples && nibbles < samples / 14 * 16 + 64 && rate >= 8000 && rate <= 48000 && be16(h + 0x0E) == 0 && be32(h + 0x18) == 2;
}

// Edge of Reality (The Sims, Bustin' Out, The Sims 2 and Pets, The Urbz, Shark Tale, Over the Hedge, Pitfall: The Lost
// Expedition): audiostr.arc is the songs one after the other, each starting on a 2 KB boundary. A song is a whole DSP
// file (head and sound) for the left channel and, 32-byte aligned after it, one for the right with the same length.
bool edgeOfReality(Container& disc, const Entry& entry, std::vector<Track>& tracks) {
  auto file = disc.open(entry);
  if (!file) return false;
  size_t found = 0;
  int misses = 0;
  for (int64_t at = 0; at + 0x60 <= file->size() && misses < 4096;) {
    uint8_t head[0x60];
    if (!file->read(at, head, sizeof head)) break;
    if (!dspHead(head)) {
      at += 0x800, ++misses;
      continue;
    }
    misses = 0;
    const int64_t bytes = (int64_t(be32(head + 4)) + 1) / 2, next = (0x60 + bytes + 0x1F) / 0x20 * 0x20;
    uint8_t right[0x60];
    const bool stereo = at + next + 0x60 <= file->size() && file->read(at + next, right, sizeof right) && dspHead(right) && be32(right) == be32(head) && be32(right + 4) == be32(head + 4);
    RawSound s;
    s.codec = 'd', s.offset = at + 0x60, s.rate = int(be32(head + 8)), s.channels = stereo ? 2 : 1;
    s.block = stereo ? int(next) : 0, s.size = stereo ? next * 2 : bytes;
    s.coefAt = at + 0x1C, s.coefStep = int(next);
    s.count = be32(head);
    if (be16(head + 0x0C)) s.loopStart = dspSamples(be32(head + 0x10)), s.loopEnd = std::min<int64_t>(s.count, dspSamples(be32(head + 0x14)) + 1);
    if (at + 0x60 + s.size > file->size()) break;
    Track t = rawTrack(entry.path, s, "Song " + std::to_string(found + 1));
    t.about = "music/" + t.title;
    tracks.push_back(std::move(t));
    ++found;
    at = (at + (stereo ? next * 2 : 0x60 + bytes) + 0x7FF) / 0x800 * 0x800;
  }
  return found > 0;
}

// Call of Duty on the Wii (Modern Warfare Reflex, World at War, Black Ops, Modern Warfare 3): sound.pak is every sound of
// the game. Its head (low byte first): "PAK0", a number, how many, the unit places are counted in, where the sounds begin.
// From 0x14 a line each: the sum of its name (sdbm's, begun at 5381, of "sound/<folder>/<name>.wds"), its place, its size.
// A sound (high byte first): how many bytes, 4 with 1 for "goes round" and 2 for two channels, samples, rate, then each
// channel's DSP head from its first address on, 0x3C bytes; the sound at 0xA0. Two channels take turns every 32 KB (every
// 16 KB in World at War); the left one's last turn is filled up, which tells the two apart.
bool callOfDuty(Container& disc, const Entry& entry, std::vector<Track>& tracks) {
  auto file = disc.open(entry);
  uint8_t top[0x14];
  if (!file || !file->read(0, top, sizeof top) || std::memcmp(top, "PAK0", 4) != 0) return false;
  const int64_t count = le32(top + 8), unit = le32(top + 12), begin = le32(top + 16);
  if (count < 1 || count > 100000 || unit < 16 || unit > 0x10000 || 0x14 + count * 12 > file->size()) return false;
  std::vector<uint8_t> list(size_t(count) * 12);
  if (!file->read(0x14, list.data(), list.size())) return false;
  struct Piece { int64_t at, size, bytes; uint32_t kind, samples, rate; };
  std::vector<Piece> pieces;
  int wide = 0, narrow = 0;
  auto left = [](const Piece& p, int64_t turn) { return 0xA0 + p.bytes + (turn - p.bytes / 2 % turn) % turn == p.size; };
  for (int64_t i = 0; i < count; ++i) {
    Piece p{begin + int64_t(le32(&list[size_t(i) * 12 + 4])) * unit, int64_t(le32(&list[size_t(i) * 12 + 8])), 0, 0, 0, 0};
    // (Its thousands of short lines and shots are in one channel and are not looked at.)
    uint8_t head[16];
    if (p.size < 0x8000 || p.at + p.size > file->size() || !file->read(p.at, head, sizeof head)) continue;
    p.bytes = be32(head), p.kind = be32(head + 4), p.samples = be32(head + 8), p.rate = be32(head + 12);
    if (p.bytes < 1 || p.bytes + 0xA0 > p.size || p.kind < 4 || p.kind > 7 || p.rate < 8000 || p.rate > 48000 || !p.samples) continue;
    if (p.samples / p.rate < 2 || (!(p.kind & 2) && p.samples / p.rate < 30)) continue;
    if (p.kind & 2) {
      const bool a = left(p, 0x8000), b = left(p, 0x4000);
      wide += a && !b, narrow += b && !a;
    }
    pieces.push_back(p);
  }
  int number = 0;
  for (const Piece& p : pieces) {
    RawSound s;
    s.codec = 'd', s.offset = p.at + 0xA0, s.rate = int(p.rate), s.channels = p.kind & 2 ? 2 : 1;
    s.block = p.kind & 2 ? (narrow > wide ? 0x4000 : 0x8000) : 0, s.size = p.kind & 2 ? p.size - 0xA0 : p.bytes;
    s.coefAt = p.at + 0x1C, s.coefStep = 0x3C, s.count = p.samples;
    if (p.kind & 1) s.loopStart = 0, s.loopEnd = p.samples;
    tracks.push_back(rawTrack(entry.path, s, "Song " + std::to_string(++number)));
  }
  return number > 0;
}

// Keen Games (Dawn of Discovery): one pack ("PAKb") of every sound: its name's number, where and how long; each a head with the bytes
// of a turn ("RADP") and one of Nintendo's for each channel, 0x60 apart. The songs are the ones in stereo.
bool keenPak(Container& disc, const Entry& entry, std::vector<Track>& tracks) {
  auto file = disc.open(entry);
  uint8_t top[8];
  if (!file || !file->read(0, top, sizeof top) || std::memcmp(top, "PAKb", 4) != 0) return false;
  const int64_t count = be32(top + 4);
  if (count < 1 || count > 100000 || 8 + count * 12 > file->size()) return false;
  std::vector<uint8_t> list(size_t(count) * 12);
  if (!file->read(8, list.data(), list.size())) return false;
  int number = 0;
  for (int64_t i = 0; i < count; ++i) {
    const int64_t at = be32(&list[size_t(i) * 12 + 4]), size = be32(&list[size_t(i) * 12 + 8]);
    uint8_t head[0x30];
    // (Thousands of spoken lines are in one channel.)
    if (size < 0x4000 || at + size > file->size() || !file->read(at, head, sizeof head) || std::memcmp(head, "RADP", 4) != 0 || head[4] != 2) continue;
    RawSound s;
    s.codec = 'h', s.offset = at + 0xE0, s.size = size - 0xE0, s.channels = 2, s.block = head[6] << 8 | head[7];
    s.rate = int(be32(head + 0x28)), s.count = be32(head + 0x20), s.coefAt = at + 0x3C, s.coefStep = 0x60;
    if (s.block < 0x100 || s.rate < 8000 || s.rate > 48000 || s.count < s.rate * 2 || s.count / 14 * 16 > s.size) continue;
    tracks.push_back(rawTrack(entry.path, s, "Song " + std::to_string(++number)));
  }
  return number > 0;
}

} // namespace

bool gameCubeStreams(Container& disc, const Entry& entry, std::vector<Track>& tracks) {
  const size_t slash = entry.path.find_last_of('/');
  const std::string name = lowerCase(slash == std::string::npos ? entry.path : entry.path.substr(slash + 1));
  if (name == "strbgm.bin") return konamiStrbgm(disc, entry, tracks);
  if (name == "audiostr.arc") return edgeOfReality(disc, entry, tracks);
  const std::string kind = extensionOf(entry.path);
  if (kind == "hip" || kind == "hop") return heavyIron(disc, entry, tracks);
  if (kind == "the") return levelLayers(disc, entry, tracks);
  if (kind == "str") return levelSong(disc, entry, tracks) || knowWonder(disc, entry, tracks);
  if (kind == "gmb") return visMusic(disc, entry, tracks);
  if (kind == "res") return resStreams(disc, entry, tracks);
  if (kind == "mcp") return konamiMusic(disc, entry, tracks);
  if (kind == "sph") return oneSide(disc, entry, tracks);
  if (kind == "blt") return boltSongs(disc, entry, tracks);
  if (kind == "gsb") return midwayLists(disc, entry, tracks);
  if (kind == "bin" && name.rfind("sd", 0) == 0) return musyxPair(disc, entry, tracks);
  if (kind == "hdl") return streamHeads(disc, entry, tracks);
  if (kind == "spt") return dragonflySong(disc, entry, tracks);
  if (kind == "bec") return becSongs(disc, entry, tracks);
  if (kind == "scg") return stocSongs(disc, entry, tracks);
  if (kind == "dfu" && name == "wad_adh.dfu") return shinySongs(disc, entry, tracks);
  // (Read with the heads beside them.)
  if (kind == "mib") return disc.find(entry.path.substr(0, slash == std::string::npos ? 0 : slash + 1) + "strmHdrs.hdl") != nullptr;
  if (kind == "ulw") return lawSong(disc, entry, tracks);
  if (kind == "adpcml") return kaosSides(disc, entry, tracks);
  if (kind == "msg") return midwayBank(disc, entry, tracks);
  if (kind == "samp") return musyxSample(disc, entry, tracks);
  if (kind == "int") return listedStream(disc, entry, tracks);
  if (kind == "sst") return listedLayers(disc, entry, tracks);
  if (kind == "dat" && capcomPcm(disc, entry, tracks)) return true;
  // (Z-Axis's short sounds: their heads aren't understood, and the general reader makes days out of them. The songs are in addZsnd.)
  if (uint8_t h[8]; kind == "zsd") {
    auto file = disc.open(entry);
    if (file && file->read(0, h, sizeof h) && std::memcmp(h, "ZSNDGCUB", 8) == 0) return true;
  }
  if (kind == "sbb") return capcomBank(disc, entry, tracks);
  if (kind == "dta") return numberedSongs(disc, entry, tracks);
  if (kind == "mus" && kromeSong(disc, entry, tracks)) return true;
  if (kind == "pak" && spawnPak(disc, entry, tracks)) return true;
  if (kind == "l") return dspSides(disc, entry, tracks);
  if (name == "sound.pak") return callOfDuty(disc, entry, tracks) || keenPak(disc, entry, tracks);
  return false;
}

} // namespace gamemusic
