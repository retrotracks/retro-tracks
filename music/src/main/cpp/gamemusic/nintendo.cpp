#include <cstdio>
#include <cstring>
#include <set>

#include "internal.h"
#include "../readers/readers.h"

namespace gamemusic {

namespace {

bool readBlock(Source& source, int64_t offset, uint32_t size, std::vector<uint8_t>& out, uint32_t limit = 64u << 20) {
  if (size == 0 || size > limit || !liesIn(offset, size, source.size())) return false;
  out.resize(size);
  return source.read(offset, out.data(), size);
}

std::string utf16Name(const uint8_t* p, uint32_t bytes) {
  std::string out;
  for (uint32_t i = 0; i + 1 < bytes; i += 2) {
    const uint16_t c = le16(p + i);
    if (c < 0x80) out += char(c);
    else if (c < 0x800) out += char(0xC0 | c >> 6), out += char(0x80 | (c & 0x3F));
    else out += char(0xE0 | c >> 12), out += char(0x80 | (c >> 6 & 0x3F)), out += char(0x80 | (c & 0x3F));
  }
  return out;
}

} // namespace

// SDAT: INFO lists streams by FAT index, SYMB names them; offsets inside an SDAT are from its own start.
void addSdatStreams(Source& image, std::vector<Entry>& files) {
  const size_t count = files.size();
  for (size_t index = 0; index < count; ++index) {
    const Entry sdat = files[index];
    uint8_t header[0x40];
    if (sdat.size < int64_t(sizeof header) || !image.read(sdat.offset, header, sizeof header)) continue;
    if (std::memcmp(header, "SDAT", 4) != 0) continue;
    // (Under another name it is there twice.)
    if (index + 1 < count && std::any_of(files.begin() + long(index) + 1, files.begin() + long(count), [&](const Entry& e) { return e.offset == sdat.offset && e.size == sdat.size; })) continue;
    std::vector<uint8_t> symb, info, fat;
    const bool named = readBlock(image, sdat.offset + le32(header + 0x10), le32(header + 0x14), symb, 8u << 20);
    if (!readBlock(image, sdat.offset + le32(header + 0x18), le32(header + 0x1C), info, 8u << 20)) continue;
    if (!readBlock(image, sdat.offset + le32(header + 0x20), le32(header + 0x24), fat, 8u << 20)) continue;
    if (info.size() < 0x28 || fat.size() < 12) continue;
    const size_t record = le32(info.data() + 8 + 7 * 4);
    if (record + 4 > info.size()) continue;
    const uint32_t streams = le32(info.data() + record);
    const uint32_t fatCount = le32(fat.data() + 8);
    const std::string base = sdat.path.substr(0, sdat.path.find_last_of('.'));
    for (uint32_t i = 0; i < streams && record + 8 + size_t(i) * 4 <= info.size(); ++i) {
      const size_t at = le32(info.data() + record + 4 + i * 4);
      if (at == 0 || at + 2 > info.size()) continue;
      const uint16_t fileId = le16(info.data() + at);
      if (fileId >= fatCount || 12 + (fileId + 1) * 16u > fat.size()) continue;
      const uint32_t offset = le32(fat.data() + 12 + fileId * 16);
      const uint32_t size = le32(fat.data() + 12 + fileId * 16 + 4);
      if (int64_t(offset) + size > sdat.size) continue;
      std::string name;
      if (named && symb.size() >= 0x28) {
        const size_t symbols = le32(symb.data() + 8 + 7 * 4);
        if (symbols + 8 + size_t(i) * 4 <= symb.size()) {
          const uint32_t text = le32(symb.data() + symbols + 4 + i * 4);
          if (text && text < symb.size()) {
            const char* p = reinterpret_cast<const char*>(symb.data() + text);
            name.assign(p, strnlen(p, symb.size() - text));
          }
        }
      }
      if (name.empty()) {
        char fallback[16];
        std::snprintf(fallback, sizeof fallback, "STRM_%03u", i);
        name = fallback;
      }
      files.push_back({base + "/" + name + ".strm", sdat.offset + offset, size});
    }
  }
}

// Retro Tracks: a DS sound archive that really is one. `h` holds at least 64 bytes.
static int64_t sdatSize(const uint8_t* h) {
  if (std::memcmp(h, "SDAT\xFF\xFE\x00\x01", 8) != 0 || le16(h + 12) != 0x40 || le16(h + 14) < 3 || le16(h + 14) > 4) return 0;
  const int64_t size = le32(h + 8), info = le32(h + 0x18), list = le32(h + 0x20);
  return info >= 0x40 && info < size && list > info && list < size ? size : 0;
}

// Sound archives under another name, or inside the game's own data files.
static void addHiddenSdats(Source& image, std::vector<Entry>& files) {
  uint8_t h[0x40];
  bool any = false;
  const size_t count = files.size();
  for (size_t i = 0; i < count; ++i) {
    const Entry e = files[i];
    if (e.size < 0x40 || !image.read(e.offset, h, sizeof h) || std::memcmp(h, "SDAT", 4) != 0) continue;
    any = true;
    std::string end = e.path.size() > 5 ? e.path.substr(e.path.size() - 5) : "";
    for (char& c : end) c = char(std::tolower(static_cast<unsigned char>(c)));
    if (end != ".sdat") files.push_back({e.path + ".sdat", e.offset, e.size});
  }
  if (any) return;
  constexpr size_t kBlock = 1 << 20;
  std::vector<uint8_t> block(kBlock + 0x40);
  int number = 0;
  for (int64_t at = 0; at + 0x40 < image.size() && number < 200; at += int64_t(kBlock)) {
    const size_t length = size_t(std::min<int64_t>(int64_t(block.size()), image.size() - at));
    if (!image.read(at, block.data(), length)) break;
    for (size_t i = 0; i + 0x40 < length && i < kBlock; i += 4) {
      if (block[i] != 'S' || block[i + 1] != 'D') continue;
      const int64_t size = sdatSize(block.data() + i), from = at + int64_t(i);
      if (!size || from + size > image.size()) continue;
      std::string inside = "rom";
      for (size_t k = 0; k < count; ++k) if (files[k].offset <= from && from < files[k].offset + files[k].size) inside = files[k].path;
      files.push_back({inside + "/sound" + std::to_string(++number) + ".sdat", from, size});
    }
  }
}

// DS cartridge: the FNT's main table gives each directory its first file ID; names are length-prefixed.
std::unique_ptr<Container> openNintendoDs(const std::shared_ptr<Source>& image) {
  uint8_t header[0x200];
  if (image->size() < int64_t(sizeof header) || !image->read(0, header, sizeof header)) return nullptr;
  if (le16(header + 0x15C) != 0xCF56) return nullptr;
  std::vector<uint8_t> fnt, fat;
  if (!readBlock(*image, le32(header + 0x40), le32(header + 0x44), fnt, 16u << 20)) return nullptr;
  if (!readBlock(*image, le32(header + 0x48), le32(header + 0x4C), fat, 16u << 20)) return nullptr;
  if (fnt.size() < 8) return nullptr;
  const uint16_t directories = le16(fnt.data() + 6);
  if (directories == 0 || directories * 8u > fnt.size()) return nullptr;

  std::vector<Entry> files;
  std::vector<std::pair<uint16_t, std::string>> pending{{0, ""}};
  std::vector<bool> seen(directories, false);  // (a folder that holds itself, in a damaged list, is opened once)
  size_t visited = 0;
  while (!pending.empty() && visited++ < directories) {
    const auto [dir, prefix] = pending.back();
    pending.pop_back();
    size_t at = le32(fnt.data() + dir * 8);
    uint16_t fileId = le16(fnt.data() + dir * 8 + 4);
    while (at < fnt.size()) {
      const uint8_t length = fnt[at++];
      if (length == 0) break;
      const uint8_t nameLength = length & 0x7F;
      if (at + nameLength > fnt.size()) break;
      const std::string name(reinterpret_cast<const char*>(fnt.data() + at), nameLength);
      at += nameLength;
      if (length & 0x80) {
        if (at + 2 > fnt.size()) break;
        const uint16_t sub = le16(fnt.data() + at) & 0x0FFF;
        at += 2;
        if (sub < directories && !seen[sub]) seen[sub] = true, pending.emplace_back(sub, prefix + name + "/");
      } else {
        if ((fileId + 1u) * 8 <= fat.size()) {
          const uint32_t start = le32(fat.data() + fileId * 8);
          const uint32_t end = le32(fat.data() + fileId * 8 + 4);
          if (end > start && int64_t(end) <= image->size()) files.push_back({prefix + name, start, int64_t(end - start)});
        }
        ++fileId;
      }
    }
  }
  addHiddenSdats(*image, files);
  addSdatStreams(*image, files);
  return std::make_unique<ListedContainer>("Nintendo DS", image, std::move(files));
}

// 3DS cartridge dump: partition 0's NCCH, readable only when its NoCrypto flag is set.
std::unique_ptr<Container> openNintendo3ds(const std::shared_ptr<Source>& image) {
  constexpr int64_t kMedia = 0x200;
  uint8_t ncsd[0x200];
  if (image->size() < 0x4000 || !image->read(0, ncsd, sizeof ncsd) || std::memcmp(ncsd + 0x100, "NCSD", 4) != 0) {
    return nullptr;
  }
  return openNcch(image, int64_t(le32(ncsd + 0x120)) * kMedia);
}

// Retro Tracks: one content file by itself (.cxi, or the first one in a .cia).
std::unique_ptr<Container> openNcch(const std::shared_ptr<Source>& image, int64_t ncchStart) {
  constexpr int64_t kMedia = 0x200;
  uint8_t ncch[0x200];
  if (!image->read(ncchStart, ncch, sizeof ncch) || std::memcmp(ncch + 0x100, "NCCH", 4) != 0) return nullptr;
  std::vector<Entry> files;
  if (!(ncch[0x18F] & 0x04)) return std::make_unique<ListedContainer>("Nintendo 3DS (encrypted)", image, files);
  const int64_t romfs = ncchStart + int64_t(le32(ncch + 0x1B0)) * kMedia;
  uint8_t ivfc[0x60];
  if (!image->read(romfs, ivfc, sizeof ivfc) || std::memcmp(ivfc, "IVFC", 4) != 0) return nullptr;
  const uint32_t masterHash = le32(ivfc + 0x08);
  const uint32_t blockLog2 = le32(ivfc + 0x4C);
  if (blockLog2 > 20) return nullptr;
  const int64_t block = int64_t(1) << blockLog2;
  const int64_t level3 = romfs + ((0x60 + masterHash + block - 1) / block) * block;
  uint8_t l3[0x28];
  if (!image->read(level3, l3, sizeof l3)) return nullptr;
  std::vector<uint8_t> dirs, metas;
  if (!readBlock(*image, level3 + le32(l3 + 0x0C), le32(l3 + 0x10), dirs, 16u << 20)) return nullptr;
  if (!readBlock(*image, level3 + le32(l3 + 0x1C), le32(l3 + 0x20), metas, 32u << 20)) return nullptr;
  const int64_t data = level3 + le32(l3 + 0x24);

  std::vector<std::pair<size_t, std::string>> pending{{0, ""}};
  std::set<size_t> seen{0};  // (folders and files each once: a damaged list may lead back into itself)
  std::set<size_t> listed;
  size_t guard = 0;
  while (!pending.empty() && guard++ < 100000) {
    const auto [dir, prefix] = pending.back();
    pending.pop_back();
    if (dir + 0x18 > dirs.size()) continue;
    for (size_t file = le32(dirs.data() + dir + 0x0C); file + 0x20 <= metas.size() && listed.insert(file).second;) {
      const uint8_t* m = metas.data() + file;
      const size_t nameBytes = le32(m + 0x1C);
      if (file + 0x20 + nameBytes > metas.size()) break;
      const int64_t at = int64_t(le64(m + 0x08)), size = int64_t(le64(m + 0x10));
      if (size >= 0 && at >= 0 && at <= image->size() && liesIn(data + at, uint64_t(size), image->size())) files.push_back({prefix + utf16Name(m + 0x20, uint32_t(std::min<size_t>(nameBytes, 1024))), data + at, size});
      file = le32(m + 0x04);
      if (files.size() > 200000) break;
    }
    for (size_t child = le32(dirs.data() + dir + 0x08); child + 0x18 <= dirs.size() && seen.insert(child).second;) {
      const uint8_t* d = dirs.data() + child;
      const size_t nameBytes = le32(d + 0x14);
      if (child + 0x18 + nameBytes > dirs.size()) break;
      pending.emplace_back(child, prefix + utf16Name(d + 0x18, uint32_t(std::min<size_t>(nameBytes, 1024))) + "/");
      child = le32(d + 0x04);
    }
  }
  return std::make_unique<ListedContainer>("Nintendo 3DS", image, std::move(files));
}

} // namespace gamemusic
