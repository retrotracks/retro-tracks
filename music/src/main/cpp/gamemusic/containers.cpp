#include <algorithm>
#include "internal.h"

#include <cstring>
#include <mutex>

#include "aes.h"

namespace gamemusic {

namespace {

// The FST is a flat array of 12-byte entries, directories naming the index past their last child. Wii partitions
// store offsets and sizes divided by 4.
bool fstFiles(Source& image, uint32_t fstOffset, uint32_t fstSize, int shift, std::vector<Entry>& files, int64_t moved = 0) {
  if (fstSize < 12 || fstSize > 64u << 20 || int64_t(fstOffset) + fstSize > image.size()) return false;
  std::vector<uint8_t> fst(fstSize);
  if (!image.read(fstOffset, fst.data(), fst.size())) return false;
  const uint32_t count = be32(fst.data() + 8);
  if (count == 0 || uint64_t(count) * 12 > fstSize) return false;
  const size_t names = size_t(count) * 12;

  auto name = [&](uint32_t index) -> std::string {
    const uint32_t at = be32(fst.data() + index * 12) & 0xFFFFFF;
    if (names + at >= fst.size()) return {};
    const char* text = reinterpret_cast<const char*>(fst.data() + names + at);
    return std::string(text, strnlen(text, std::min<size_t>(1024, fst.size() - names - at)));
  };

  std::vector<std::pair<uint32_t, std::string>> parents{{count, ""}};
  for (uint32_t i = 1; i < count; ++i) {
    while (parents.size() > 1 && i >= parents.back().first) parents.pop_back();
    const uint8_t* e = fst.data() + i * 12;
    const std::string path = parents.back().second + name(i);
    if (e[0] & 1) {
      const uint32_t next = be32(e + 8);
      if (next <= i || next > count || parents.size() > 100) return false;
      parents.emplace_back(next, path + "/");
    } else {
      const int64_t offset = (int64_t(be32(e + 4)) << shift) + moved;
      const int64_t size = be32(e + 8);
      if (offset >= 0 && offset + size <= image.size()) files.push_back({path, offset, size});
    }
  }
  return true;
}

// A Wii partition's clusters: 0x400 bytes of hashes, then 0x7C00 of data in AES-CBC under the title key, the IV
// being the last 16 bytes of the still-encrypted hash area.
class WiiPartition : public Source {
public:
  WiiPartition(std::shared_ptr<Source> image, int64_t start, int64_t size, const uint8_t key[16])
      : image_(std::move(image)), start_(start), clusters_(size / kCluster), aes_(key) {}
  int64_t size() const override { return clusters_ * kData; }
  bool read(int64_t offset, void* destination, size_t length) override {
    if (!liesIn(offset, length, size())) return false;
    std::lock_guard<std::mutex> lock(mutex_);
    auto* out = static_cast<uint8_t*>(destination);
    while (length > 0) {
      const int64_t cluster = offset / kData;
      if (cluster != cached_) {
        cached_ = -1;
        if (!image_->read(start_ + cluster * kCluster, raw_, kCluster)) return false;
        aes_.decryptCbc(raw_ + 0x3D0, raw_ + 0x400, kData);
        cached_ = cluster;
      }
      const int64_t within = offset % kData;
      const size_t take = size_t(std::min<int64_t>(int64_t(length), kData - within));
      std::memcpy(out, raw_ + 0x400 + within, take);
      out += take;
      offset += int64_t(take);
      length -= take;
    }
    return true;
  }

private:
  static constexpr int64_t kCluster = 0x8000;
  static constexpr int64_t kData = 0x7C00;
  std::shared_ptr<Source> image_;
  int64_t start_, clusters_;
  Aes128 aes_;
  std::mutex mutex_;
  uint8_t raw_[kCluster];
  int64_t cached_ = -1;
};

// A few bytes of ours, then parts of the disc, one behind the other.
class PartsSource : public Source {
public:
  PartsSource(std::shared_ptr<Source> image, std::vector<uint8_t> head, std::vector<std::pair<int64_t, int64_t>> parts) : image_(std::move(image)), head_(std::move(head)), parts_(std::move(parts)) {
    size_ = int64_t(head_.size());
    for (const auto& p : parts_) size_ += p.second;
  }
  int64_t size() const override { return size_; }
  bool read(int64_t offset, void* destination, size_t length) override {
    if (!liesIn(offset, length, size_)) return false;
    auto* out = static_cast<uint8_t*>(destination);
    auto take = [&](int64_t from, int64_t size, auto&& copy) {
      if (!length || offset < from || offset >= from + size) return true;
      const size_t n = size_t(std::min<int64_t>(int64_t(length), from + size - offset));
      if (!copy(offset - from, out, n)) return false;
      out += n, offset += int64_t(n), length -= n;
      return true;
    };
    int64_t from = int64_t(head_.size());
    if (!take(0, from, [&](int64_t at, uint8_t* to, size_t n) { return std::memcpy(to, head_.data() + at, n), true; })) return false;
    for (const auto& p : parts_) {
      if (!take(from, p.second, [&](int64_t at, uint8_t* to, size_t n) { return image_->read(p.first + at, to, n); })) return false;
      from += p.second;
    }
    return length == 0;
  }

private:
  std::shared_ptr<Source> image_;
  std::vector<uint8_t> head_;
  std::vector<std::pair<int64_t, int64_t>> parts_;
  int64_t size_;
};

} // namespace

// A small disc inside another (".tgc": a collection's games, a demo): where its list of files is and how long, where its program is and how long, where its files
// begin here and where its list thinks they do.
std::unique_ptr<Container> openSmallDisc(const std::shared_ptr<Source>& image, const uint8_t* h) {
  std::vector<Entry> files;
  if (!fstFiles(*image, be32(h + 0x10), be32(h + 0x14), 0, files, int64_t(be32(h + 0x24)) - be32(h + 0x34))) return nullptr;
  const int64_t program = be32(h + 0x1c), size = be32(h + 0x20);
  if (program && size && program + size <= image->size()) files.push_back({"&&systemdata/main.dol", program, size});
  return std::make_unique<ListedContainer>("GameCube", image, std::move(files));
}

std::unique_ptr<Container> openGameCube(const std::shared_ptr<Source>& image) {
  uint8_t header[0x440];
  if (image->size() < int64_t(sizeof header) || !image->read(0, header, sizeof header)) return nullptr;
  if (be32(header) == 0xAE0F38A2u) return openSmallDisc(image, header);
  if (be32(header + 0x1c) != 0xC2339F3Du) return nullptr;
  std::vector<Entry> files;
  if (!fstFiles(*image, be32(header + 0x424), be32(header + 0x428), 0, files)) return nullptr;
  // Retro Tracks: the game's program, which some games keep their sound set-up in (Super Mario Sunshine). In a made-up
  // folder, as Dolphin names it, that does not count in the game's fingerprint (identity.cpp).
  const uint32_t dol = be32(header + 0x420);
  uint8_t head[0x100];
  if (dol && int64_t(dol) + 0x100 <= image->size() && image->read(dol, head, sizeof head)) {
    uint32_t end = 0x100;
    for (int i = 0; i < 18; ++i) {
      const uint32_t at = be32(head + i * 4), size = be32(head + 0x90 + i * 4);
      if (at && size && at < (32u << 20) && size < (32u << 20)) end = std::max(end, at + size);
    }
    if (int64_t(dol) + end <= image->size()) files.push_back({"&&systemdata/main.dol", int64_t(dol), int64_t(end)});
  }
  // Animal Crossing came from the Nintendo 64 with that console's sound library: its songs, instruments and samples in "audiorom.img", the lists of them in
  // the program. Put together (after "JNES", where the program begins and how long it is) they are read as a cartridge is (n64_music.cpp).
  const auto songs = std::find_if(files.begin(), files.end(), [](const Entry& e) { return e.path == "audiorom.img"; });
  if (songs != files.end() && files.back().path == "&&systemdata/main.dol") {
    const Entry program = files.back(), sound = *songs;
    std::vector<uint8_t> mark(16);
    std::memcpy(mark.data(), "JNES", 4);
    for (int b = 0; b < 4; ++b) mark[size_t(4 + b)] = uint8_t(mark.size() >> (24 - 8 * b)), mark[size_t(8 + b)] = uint8_t(program.size >> (24 - 8 * b));
    files.push_back({"&&systemdata/audiorom.n64", -1, int64_t(mark.size()) + program.size + sound.size});
    return std::make_unique<ListedContainer>("GameCube", image, std::move(files), [image, mark, program, sound](const Entry& e) -> std::shared_ptr<Source> {
      if (e.offset >= 0) return slice(image, e.offset, e.size);
      return std::make_shared<PartsSource>(image, mark, std::vector<std::pair<int64_t, int64_t>>{{program.offset, program.size}, {sound.offset, sound.size}});
    }, image);
  }
  return std::make_unique<ListedContainer>("GameCube", image, std::move(files));
}

std::unique_ptr<Container> openWii(const std::shared_ptr<Source>& image) {
  uint8_t header[0x20], table[8];
  if (image->size() < 0x50000 || !image->read(0, header, sizeof header) || be32(header + 0x18) != 0x5D1C9EA3u) return nullptr;
  uint8_t common[16];
  if (!wiiCommonKey(common)) return std::make_unique<ListedContainer>("Wii (keys missing)", image, std::vector<Entry>{});
  // (Four lists of partitions: where each is and what, 0 the game, 1 an update, else a channel's four letters.)
  std::vector<std::shared_ptr<Source>> others;
  for (int list = 0; list < 4; ++list) {
    if (!image->read(0x40000 + list * 8, table, sizeof table)) break;
    const uint32_t count = std::min<uint32_t>(be32(table), 32);
    for (uint32_t i = 0; i < count; ++i) {
      uint8_t entry[8], ticket[0x2C0];
      if (!image->read((int64_t(be32(table + 4)) << 2) + i * 8, entry, sizeof entry) || be32(entry + 4) < 0x10000) continue;
      const int64_t partition = int64_t(be32(entry)) << 2;
      if (!image->read(partition, ticket, sizeof ticket) || ticket[0x1F1] != 0) continue;
      uint8_t iv[16] = {}, key[16];
      std::memcpy(iv, ticket + 0x1DC, 8), std::memcpy(key, ticket + 0x1BF, 16);
      Aes128(common).decryptCbc(iv, key, 16);
      const int64_t start = partition + (int64_t(be32(ticket + 0x2B8)) << 2), size = int64_t(be32(ticket + 0x2BC)) << 2;
      if (size > 0x10000 && start + size <= image->size()) others.push_back(std::make_shared<WiiPartition>(image, start, size, key));
    }
  }
  if (!image->read(0x40000, table, sizeof table)) return nullptr;
  const uint32_t count = std::min<uint32_t>(be32(table), 16);
  const int64_t entries = int64_t(be32(table + 4)) << 2;
  for (uint32_t i = 0; i < count; ++i) {
    uint8_t entry[8];
    if (!image->read(entries + i * 8, entry, sizeof entry) || be32(entry + 4) != 0) continue;
    const int64_t partition = int64_t(be32(entry)) << 2;
    uint8_t ticket[0x2C0];
    if (!image->read(partition, ticket, sizeof ticket)) return nullptr;
    // Korean discs use another common key; only the retail one is taken from the player's keys.
    if (ticket[0x1F1] != 0) return nullptr;
    uint8_t iv[16] = {}, key[16];
    std::memcpy(iv, ticket + 0x1DC, 8);
    std::memcpy(key, ticket + 0x1BF, 16);
    Aes128(common).decryptCbc(iv, key, 16);
    const int64_t dataStart = partition + (int64_t(be32(ticket + 0x2B8)) << 2);
    const int64_t dataSize = int64_t(be32(ticket + 0x2BC)) << 2;
    if (dataStart + dataSize > image->size()) return nullptr;
    auto data = std::make_shared<WiiPartition>(image, dataStart, dataSize, key);
    uint8_t inner[0x440];
    if (!data->read(0, inner, sizeof inner)) return nullptr;
    std::vector<Entry> files;
    if (!fstFiles(*data, be32(inner + 0x424) << 2, be32(inner + 0x428) << 2, 2, files)) return nullptr;
    return withPartitions(std::make_unique<ListedContainer>("Wii", data, std::move(files)), data, std::move(others));
  }
  return nullptr;
}

// Retro Tracks: a disc's other partitions beside its game (Super Smash Bros. Brawl: the old games its "Masterpieces" play), each shown as one file
// "&&systemdata/part<n>.vc", read as a game inside this one (readers/open.cpp).
std::unique_ptr<Container> withPartitions(std::unique_ptr<Container> game, std::shared_ptr<Source> data, std::vector<std::shared_ptr<Source>> others) {
  // (Not the console's own update, which lies there too: its files are all under "_sys".)
  std::erase_if(others, [](const std::shared_ptr<Source>& s) {
    uint8_t inner[0x440];
    if (!s->read(0, inner, sizeof inner) || be32(inner + 0x18) != 0x5D1C9EA3u) return true;
    const uint32_t size = be32(inner + 0x428) << 2;
    std::vector<uint8_t> list(std::min<uint32_t>(size, 1 << 16));
    if (list.size() < 24 || !s->read(int64_t(be32(inner + 0x424)) << 2, list.data(), list.size())) return true;
    const uint8_t mark[] = {'_', 's', 'y', 's', 0};
    return std::search(list.begin(), list.end(), mark, mark + 5) != list.end();
  });
  if (!game || others.empty()) return game;
  std::vector<Entry> files = game->files();
  for (size_t i = 0; i < others.size(); ++i) files.push_back({"&&systemdata/part" + std::to_string(i + 1) + ".vc", -1 - int64_t(i), others[i]->size()});
  return std::make_unique<ListedContainer>("Wii", data, std::move(files), [data, others](const Entry& e) -> std::shared_ptr<Source> {
    if (e.offset >= 0) return slice(data, e.offset, e.size);
    return others[size_t(-1 - e.offset)];
  }, data);
}

// Retro Tracks: a Super Nintendo cartridge as the Wii's Virtual Console keeps it: its samples are taken out. Each block of nine bytes reads "PCMF", the
// place of its 16 samples in the .pcm file (24 bits, low byte first), its flags (filter, loop, end; the shift is left out) and a mark. With flag 0x10 the
// place is a line of the .var list instead (six bytes: a mark, the line of the same block after another history, the place). The block is found again by
// trying every shift until the 16 samples come out as they are kept.
class HeldBytes : public Source {
public:
  explicit HeldBytes(std::vector<uint8_t> bytes) : bytes_(std::move(bytes)) {}
  int64_t size() const override { return int64_t(bytes_.size()); }
  bool read(int64_t offset, void* out, size_t size) override {
    if (offset < 0 || offset + int64_t(size) > int64_t(bytes_.size())) return false;
    std::memcpy(out, bytes_.data() + offset, size);
    return true;
  }

private:
  std::vector<uint8_t> bytes_;
};

static std::vector<uint8_t> wholeCartridge(Source& romFile, Source& pcmFile, Source* varFile) {
  std::vector<uint8_t> rom(static_cast<size_t>(romFile.size())), pcm(static_cast<size_t>(pcmFile.size())), var(varFile ? static_cast<size_t>(varFile->size()) : 0);
  if (!romFile.read(0, rom.data(), rom.size()) || !pcmFile.read(0, pcm.data(), pcm.size()) || (!var.empty() && !varFile->read(0, var.data(), var.size()))) return {};
  const auto sample = [&](size_t i) { return int(int16_t(pcm[i * 2] << 8 | pcm[i * 2 + 1])); };
  for (size_t i = 0; i + 9 <= rom.size();) {
    if (std::memcmp(&rom[i], "PCMF", 4) != 0) { ++i; continue; }
    size_t at = rom[i + 4] | rom[i + 5] << 8 | rom[i + 6] << 16;
    const int flags = rom[i + 7] & 15, filter = flags >> 2;
    if (rom[i + 7] & 0x10) {
      const size_t line = (at & 0xFFFF) * 6;
      if (line + 6 > var.size()) { i += 9; continue; }
      at = var[line + 3] | var[line + 4] << 8 | var[line + 5] << 16;
    }
    uint8_t block[9] = {uint8_t(flags)};
    bool found = false;
    for (int start = 0; start < 2 && !found && (at + 16) * 2 <= pcm.size(); ++start) {
      for (int shift = 12; shift >= 0 && !found; --shift) {
        int p1 = start || at < 2 ? 0 : sample(at - 1), p2 = start || at < 2 ? 0 : sample(at - 2), k = 0;
        for (; k < 16; ++k) {
          const int a = p1 >> 1, b = p2 >> 1, want = sample(at + k);
          const int guess = filter == 0 ? 0 : filter == 1 ? a + (-a >> 4) : filter == 2 ? a * 2 + (-a * 3 >> 5) - b + (b >> 4) : a * 2 + (-a * 13 >> 6) - b + (b * 3 >> 4);
          int nibble = -8;
          for (; nibble < 8; ++nibble) {
            if (int(int16_t(std::clamp((nibble * (1 << shift) >> 1) + guess, -32768, 32767) * 2)) == want) break;
          }
          if (nibble == 8) break;
          block[1 + k / 2] = uint8_t(k & 1 ? block[1 + k / 2] | (nibble & 15) : (nibble & 15) << 4);
          p2 = p1, p1 = want;
        }
        if (k == 16) block[0] = uint8_t(shift << 4 | flags), found = true;
      }
    }
    if (!found) std::memset(block + 1, 0, 8);
    std::memcpy(&rom[i], block, 9);
    i += 9;
  }
  return rom;
}

std::vector<uint8_t> rejoinedCartridge(Source& rom, Source& pcm, Source* var) { return wholeCartridge(rom, pcm, var); }

// An old game's own channel (the partitions above, a small disc of its own): its files, its program, and its Super Nintendo cartridge made whole.
std::unique_ptr<Container> openOldGame(const std::shared_ptr<Source>& data) {
  uint8_t inner[0x440], h[0x100];
  if (!data->read(0, inner, sizeof inner) || be32(inner + 0x18) != 0x5D1C9EA3u) return nullptr;
  std::vector<Entry> files;
  if (!fstFiles(*data, be32(inner + 0x424) << 2, be32(inner + 0x428) << 2, 2, files)) return nullptr;
  const int64_t program = int64_t(be32(inner + 0x420)) << 2;
  Entry rom, pcm, var;
  for (const Entry& e : files) {
    const std::string end = e.path.size() > 4 ? e.path.substr(e.path.size() - 4) : "";
    if (end == ".rom") rom = e;
    if (end == ".pcm") pcm = e;
    if (end == ".var") var = e;
  }
  if (program && data->read(program, h, sizeof h)) {
    int64_t size = 0;
    for (int i = 0; i < 18; ++i) size = std::max(size, int64_t(be32(h + i * 4)) + be32(h + 0x90 + i * 4));
    if (size > 0x100 && program + size <= data->size()) files.push_back({"&&systemdata/main.dol", program, size});
  }
  if (rom.size >= 0x8000 && rom.size <= (8 << 20) && pcm.size >= 32) files.push_back({"&&systemdata/cartridge.sfc", -1, rom.size});
  return std::make_unique<ListedContainer>("Wii", data, std::move(files), [data, rom, pcm, var](const Entry& e) -> std::shared_ptr<Source> {
    if (e.offset >= 0) return slice(data, e.offset, e.size);
    const auto lines = var.size ? slice(data, var.offset, var.size) : nullptr;
    auto whole = wholeCartridge(*slice(data, rom.offset, rom.size), *slice(data, pcm.offset, pcm.size), lines.get());
    if (whole.empty()) return nullptr;
    return std::make_shared<HeldBytes>(std::move(whole));
  }, data);
}

// Retro Tracks: a partition an RVZ keeps decrypted.
std::unique_ptr<Container> openWiiPartition(const std::shared_ptr<Source>& data) {
  uint8_t inner[0x440];
  if (!data->read(0, inner, sizeof inner)) return nullptr;
  std::vector<Entry> files;
  if (!fstFiles(*data, be32(inner + 0x424) << 2, be32(inner + 0x428) << 2, 2, files)) return nullptr;
  return std::make_unique<ListedContainer>("Wii", data, std::move(files));
}

// A GBA cartridge has no file system: the whole ROM is its one entry.
std::unique_ptr<Container> openGba(const std::shared_ptr<Source>& image) {
  uint8_t header[0xC0];
  if (image->size() < 0x200 || image->size() > (32 << 20) || !image->read(0, header, sizeof header) || header[0xB2] != 0x96) {
    return nullptr;
  }
  return std::make_unique<ListedContainer>("Game Boy Advance", image, std::vector<Entry>{{"rom.gba", 0, image->size()}});
}

// Nor has a Nintendo 64 cartridge, in any of the three orders its bytes are kept in.
std::unique_ptr<Container> openN64(const std::shared_ptr<Source>& image) {
  uint8_t header[4];
  if (image->size() < (256 << 10) || image->size() > (128 << 20) || !image->read(0, header, sizeof header)) return nullptr;
  const uint32_t mark = be32(header);
  // A 64DD disk (.ndd as the developer's tools and No-Intro keep it: block after block in reading order). It has no list of
  // files the tools agree on either: read as a cartridge is, the songs lie in it the same way.
  if (image->size() == 0x3DEC800 && (mark == 0xE848D316 || mark == 0x2263EE56 || !mark))
    return std::make_unique<ListedContainer>("Nintendo 64DD", image, std::vector<Entry>{{"rom.n64", 0, image->size()}});
  if (mark != 0x80371240 && mark != 0x37804012 && mark != 0x40123780) return nullptr;
  return std::make_unique<ListedContainer>("Nintendo 64", image, std::vector<Entry>{{"rom.n64", 0, image->size()}});
}

std::unique_ptr<Container> openContainer(std::shared_ptr<Source> image) {
  if (!image) return nullptr;
  if (auto cso = openCso(image)) image = cso;
  for (auto open : {openChd, openGameCube, openWii, openNintendoDs, openNintendo3ds, openWiiU, openN64, openIso9660, openOpera, openCdi, openGba}) {
    if (auto container = open(image)) return container;
  }
  return nullptr;
}

} // namespace gamemusic
