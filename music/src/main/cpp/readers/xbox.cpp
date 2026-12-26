// Xbox and Xbox 360: game discs (XDVDFS), downloaded games (STFS) and discs installed as "Games on Demand" (SVOD).
#include "readers.h"

#include <dirent.h>

#include <algorithm>
#include <cstring>
#include <set>

namespace gamemusic {

namespace {

constexpr char kMedia[] = "MICROSOFT*XBOX*MEDIA";

// The directories are binary trees of entries, each directory in its own run of 2048-byte sectors.
bool walk(Source& image, int64_t base, uint32_t sector, uint32_t size, std::vector<Entry>& files) {
  struct Folder {
    uint32_t sector, size;
    std::string prefix;
  };
  std::vector<Folder> pending{{sector, size, ""}};
  std::set<uint32_t> opened;  // (each folder once: in a damaged list one may hold itself)
  size_t guard = 0;
  while (!pending.empty() && guard++ < 100000) {
    const Folder folder = pending.back();
    pending.pop_back();
    if (folder.size == 0 || folder.size > (16u << 20) || folder.prefix.size() > 4096 || !opened.insert(folder.sector).second) continue;
    std::vector<uint8_t> list(folder.size);
    if (!image.read(base + int64_t(folder.sector) * 2048, list.data(), list.size())) {
      if (folder.prefix.empty()) return false;
      continue;
    }
    std::vector<uint32_t> nodes{0};
    std::set<uint32_t> seen;
    while (!nodes.empty()) {
      const uint32_t at = nodes.back();
      nodes.pop_back();
      if (at + 14 > list.size() || !seen.insert(at).second) continue;
      const uint8_t* e = list.data() + at;
      const uint32_t left = le16(e), right = le16(e + 2);
      if (left == 0xFFFF) continue;
      if (left) nodes.push_back(left * 4);
      if (right && right != 0xFFFF) nodes.push_back(right * 4);
      const uint32_t start = le32(e + 4), bytes = le32(e + 8);
      const size_t length = e[13];
      if (length == 0 || at + 14 + length > list.size()) continue;
      const std::string name = folder.prefix + std::string(reinterpret_cast<const char*>(e + 14), length);
      if (e[12] & 0x10) pending.push_back({start, bytes, name + "/"});
      else files.push_back({name, base + int64_t(start) * 2048, bytes});
    }
  }
  return !files.empty();
}

uint32_t le24(const uint8_t* p) { return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16; }
uint32_t be24(const uint8_t* p) { return uint32_t(p[0]) << 16 | uint32_t(p[1]) << 8 | p[2]; }

struct Stfs {
  std::shared_ptr<Source> data;
  uint32_t tables = 1, total = 0;
  bool readOnly = true, rootSecond = false;
  std::map<int64_t, std::vector<uint8_t>> held;
  static constexpr uint32_t kLevel[3] = {170, 170 * 170, 170 * 170 * 170};

  int64_t blockAt(uint32_t block) const {
    uint64_t at = block;
    for (uint32_t level : kLevel) {
      at += uint64_t((block + level) / level) * tables;
      if (block < level) break;
    }
    return int64_t(at) << 12;
  }

  int64_t tableAt(uint32_t block, int level) const {
    const uint32_t step0 = kLevel[0] + tables, step1 = kLevel[1] + (kLevel[0] + 1) * tables;
    if (level == 2) return int64_t(step1) << 12;
    const uint32_t steps[2] = {step0, step1};
    if (block < kLevel[level]) return level == 0 ? 0 : int64_t(step0) << 12;
    uint32_t at = block / kLevel[level] * steps[level];
    if (level == 0) {
      at += (block / kLevel[1] + 1) * tables;
      if (block < kLevel[1]) return int64_t(at) << 12;
    }
    return int64_t(at + tables) << 12;
  }

  const uint8_t* entry(int64_t table, uint32_t record) {
    auto found = held.find(table);
    if (found == held.end()) {
      std::vector<uint8_t> bytes(4096);
      if (!data->read(table, bytes.data(), bytes.size())) return nullptr;
      if (held.size() > 64) held.clear();
      found = held.emplace(table, std::move(bytes)).first;
    }
    return found->second.data() + record * 24;
  }

  uint32_t next(uint32_t block) {
    int levels = 0;
    while (levels < 2 && total >= kLevel[levels]) ++levels;
    int64_t second = rootSecond ? 4096 : 0;
    if (readOnly) second = 0, levels = 0;
    for (int level = levels; level >= 0; --level) {
      const uint32_t record = level == 0 ? block % 170 : block / kLevel[level - 1] % 170;
      const uint8_t* e = entry(tableAt(block, level) + second, record);
      if (!e) return 0xFFFFFF;
      const uint32_t info = be32(e + 20);
      if (level == 0) return info & 0xFFFFFF;
      second = info & 0x40000000 ? 4096 : 0;
    }
    return 0xFFFFFF;
  }
};

class StfsFile : public Source {
public:
  StfsFile(std::shared_ptr<Source> data, std::vector<int64_t> blocks, int64_t size)
      : data_(std::move(data)), blocks_(std::move(blocks)), size_(size) {}
  int64_t size() const override { return size_; }
  bool read(int64_t offset, void* destination, size_t length) override {
    if (!liesIn(offset, length, size_)) return false;
    auto* out = static_cast<uint8_t*>(destination);
    while (length > 0) {
      size_t block = size_t(offset >> 12);
      const size_t within = size_t(offset & 4095);
      // Blocks that follow one another are read in one go.
      size_t run = 1;
      while (run * 4096 < within + length && block + run < blocks_.size() && blocks_[block + run] == blocks_[block] + int64_t(run) * 4096) ++run;
      const size_t take = std::min(length, run * 4096 - within);
      if (!data_->read(blocks_[block] + int64_t(within), out, take)) return false;
      out += take;
      offset += int64_t(take);
      length -= take;
    }
    return true;
  }

private:
  std::shared_ptr<Source> data_;
  std::vector<int64_t> blocks_;
  int64_t size_;
};

struct StfsEntry {
  uint32_t start, length;
  bool contiguous;
};

class SvodVolume : public Source {
public:
  SvodVolume(std::vector<std::shared_ptr<Source>> files, uint32_t first, bool enhanced, int64_t base)
      : files_(std::move(files)), first_(first), enhanced_(enhanced), base_(base) {}
  int64_t size() const override { return int64_t(1) << 40; }
  bool read(int64_t offset, void* destination, size_t length) override {
    auto* out = static_cast<uint8_t*>(destination);
    while (length > 0) {
      const size_t within = size_t(offset % 2048);
      const size_t take = std::min<size_t>(length, 2048 - within);
      int64_t block = offset / 2048 - int64_t(first_) * 2 + (enhanced_ ? 2 : 0);
      if (block < 0) return false;
      int64_t file = block / 0x14388;
      block %= 0x14388;
      const int64_t tables = block / 0x198 + 1;
      int64_t at = block * 2048 + tables * 4096 + (tables / 0xA1C4 + 1) * 4096 + base_;
      if (at >= 0xA290000 && base_ == 0) file += 1, at = at % 0xA290000 + 0x2000;
      if (size_t(file) >= files_.size() || !files_[size_t(file)]->read(at + int64_t(within), out, take)) return false;
      out += take;
      offset += int64_t(take);
      length -= take;
    }
    return true;
  }

private:
  std::vector<std::shared_ptr<Source>> files_;
  uint32_t first_;
  bool enhanced_;
  int64_t base_;
};

std::unique_ptr<Container> openSvod(const std::shared_ptr<Source>& image, const std::string& path, const uint8_t* descriptor) {
  std::vector<std::shared_ptr<Source>> files;
  if (DIR* folder = opendir((path + ".data").c_str())) {
    std::vector<std::string> names;
    while (dirent* e = readdir(folder)) if (e->d_name[0] != '.') names.push_back(e->d_name);
    closedir(folder);
    std::sort(names.begin(), names.end());
    for (const auto& name : names) {
      auto file = openFile(path + ".data/" + name);
      if (!file) return nullptr;
      files.push_back(std::move(file));
    }
  } else {
    files.push_back(image);
  }
  auto media = [&](int64_t at) {
    char text[20];
    return files[0]->read(at, text, sizeof text) && std::memcmp(text, kMedia, 20) == 0;
  };
  int64_t at, base = 0;
  bool enhanced = (descriptor[0x18] & 0x40) != 0;
  if (media(0x2000)) at = 0x2000;
  else if (media(0x12000)) at = 0x12000, base = 0x10000, enhanced = false;
  else if (media(0xD000)) at = 0xD000, base = 0xB000, enhanced = false;
  else return nullptr;
  uint8_t root[8];
  if (!files[0]->read(at + 20, root, 8)) return nullptr;
  auto volume = std::make_shared<SvodVolume>(std::move(files), le24(descriptor + 0x1C), enhanced, base);
  std::vector<Entry> entries;
  if (!walk(*volume, 0, le32(root), le32(root + 4), entries)) return nullptr;
  return std::make_unique<ListedContainer>("Xbox 360", volume, std::move(entries));
}

} // namespace

std::unique_ptr<Container> openXboxDisc(const std::shared_ptr<Source>& image) {
  for (int64_t base : {int64_t(0), int64_t(0x18300000), int64_t(0xFD90000), int64_t(0x2080000), int64_t(0x89D80000)}) {
    uint8_t head[28];
    if (image->size() < base + 0x11000 || !image->read(base + 0x10000, head, sizeof head) || std::memcmp(head, kMedia, 20) != 0) continue;
    std::vector<Entry> files;
    if (walk(*image, base, le32(head + 20), le32(head + 24), files)) {
      return std::make_unique<ListedContainer>(base == 0xFD90000 || base == 0x2080000 || base == 0x89D80000 ? "Xbox 360" : "Xbox", image, std::move(files));
    }
  }
  return nullptr;
}

std::unique_ptr<Container> openStfs(const std::shared_ptr<Source>& image, const std::string& path) {
  uint8_t head[0x3B0];
  if (image->size() < 0xB000 || !image->read(0, head, sizeof head)) return nullptr;
  if (std::memcmp(head, "CON ", 4) && std::memcmp(head, "LIVE", 4) && std::memcmp(head, "PIRS", 4)) return nullptr;
  const uint8_t* descriptor = head + 0x379;
  if (be32(head + 0x3A9) == 1) return openSvod(image, path, descriptor);
  const int64_t start = (int64_t(be32(head + 0x340)) + 0xFFF) & ~int64_t(0xFFF);
  auto stfs = std::make_shared<Stfs>();
  stfs->data = slice(image, start, image->size() - start);
  if (!stfs->data) return nullptr;
  stfs->readOnly = (descriptor[2] & 1) != 0;
  stfs->rootSecond = (descriptor[2] & 2) != 0;
  stfs->tables = stfs->readOnly ? 1 : 2;
  stfs->total = be32(descriptor + 0x1C);

  std::vector<Entry> files;
  auto entries = std::make_shared<std::vector<StfsEntry>>();
  std::vector<std::string> folders;  // by place in the table; files leave an empty one
  uint32_t block = le24(descriptor + 5);
  const uint32_t count = le16(descriptor + 3);
  for (uint32_t i = 0; i < count && block != 0xFFFFFF; ++i, block = stfs->next(block)) {
    uint8_t table[4096];
    if (!stfs->data->read(stfs->blockAt(block), table, sizeof table)) break;
    for (int k = 0; k < 64; ++k) {
      const uint8_t* e = table + k * 64;
      if (e[0] == 0) break;
      const uint16_t parent = be16(e + 0x32);
      std::string name(reinterpret_cast<const char*>(e), e[0x28] & 0x3F);
      if (parent != 0xFFFF && parent < folders.size()) name = folders[parent] + name;
      if (e[0x28] & 0x80) {
        folders.push_back(name + "/");
        continue;
      }
      folders.emplace_back();
      files.push_back({name, int64_t(entries->size()), be32(e + 0x34)});
      entries->push_back({le24(e + 0x2F), be32(e + 0x34), (e[0x28] & 0x40) != 0});
    }
  }
  if (files.empty()) return nullptr;
  auto guard = std::make_shared<std::mutex>();
  return std::make_unique<ListedContainer>("Xbox 360", image, std::move(files), [stfs, entries, guard](const Entry& entry) -> std::shared_ptr<Source> {
    if (entry.offset < 0 || size_t(entry.offset) >= entries->size()) return nullptr;
    const StfsEntry& e = (*entries)[size_t(entry.offset)];
    std::vector<int64_t> blocks;
    std::lock_guard<std::mutex> lock(*guard);
    uint32_t at = e.start;
    for (int64_t left = e.length; left > 0; left -= 4096) {
      if (at == 0xFFFFFF) return nullptr;
      blocks.push_back(stfs->blockAt(at));
      at = e.contiguous ? at + 1 : stfs->next(at);
    }
    return std::make_shared<StfsFile>(stfs->data, std::move(blocks), e.length);
  });
}

} // namespace gamemusic
