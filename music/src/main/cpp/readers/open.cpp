// The way in: a game by its path, whatever it is packed as.
#include "readers.h"
#include "boards.h"
#include "dos.h"
#include "amiga.h"
#include "arduboy.h"
#include "pico8.h"

#include <dirent.h>
#include <sys/stat.h>
#include <zlib.h>
#include <zstd.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>

#include "../chips/gba.h"
#include "../gamemusic/aes.h"
#include "../gamemusic/nds_packs.h"
#include "../gamemusic/sha256.h"
#include "../packs/packs.h"

namespace gamemusic {

namespace {

bool folderAt(const std::string& path) {
  struct stat info {};
  return stat(path.c_str(), &info) == 0 && S_ISDIR(info.st_mode);
}

bool fileAt(const std::string& path) {
  struct stat info {};
  return stat(path.c_str(), &info) == 0 && S_ISREG(info.st_mode);
}

class Folder : public Container {
public:
  explicit Folder(std::string root) : root_(std::move(root)) { list("", 0); std::sort(files_.begin(), files_.end(), [](const Entry& a, const Entry& b) { return a.path < b.path; }); }
  const char* format() const override { return "Folder"; }
  const std::vector<Entry>& files() const override { return files_; }
  std::shared_ptr<Source> open(const Entry& entry) override { return openFile(root_ + "/" + entry.path); }

private:
  void list(const std::string& under, int depth) {
    DIR* folder = opendir((root_ + "/" + under).c_str());
    if (!folder) return;
    while (dirent* e = readdir(folder)) {
      if (e->d_name[0] == '.') continue;
      const std::string path = under + e->d_name;
      struct stat info {};
      if (stat((root_ + "/" + path).c_str(), &info) != 0) continue;
      if (S_ISDIR(info.st_mode)) {
        if (depth < 24) list(path + "/", depth + 1);
      } else if (info.st_size > 0 && files_.size() < 500000) {
        files_.push_back({path, 0, int64_t(info.st_size)});
      }
    }
    closedir(folder);
  }
  std::string root_;
  std::vector<Entry> files_;
};

// Several files as one (a Wii game split for a FAT card).
class Joined : public Source {
public:
  explicit Joined(std::vector<std::shared_ptr<Source>> parts) : parts_(std::move(parts)) { for (auto& p : parts_) size_ += p->size(); }
  int64_t size() const override { return size_; }
  bool read(int64_t offset, void* destination, size_t length) override {
    if (!liesIn(offset, length, size_)) return false;
    auto* out = static_cast<uint8_t*>(destination);
    for (auto& part : parts_) {
      if (length == 0) break;
      if (offset >= part->size()) {
        offset -= part->size();
        continue;
      }
      const size_t take = size_t(std::min<int64_t>(int64_t(length), part->size() - offset));
      if (!part->read(offset, out, take)) return false;
      out += take;
      length -= take;
      offset = 0;
    }
    return length == 0;
  }

private:
  std::vector<std::shared_ptr<Source>> parts_;
  int64_t size_ = 0;
};

// Every disc of a game, each in its own folder.
class Discs : public Container {
public:
  void add(std::unique_ptr<Container> disc) {
    const std::string prefix = "Disc " + std::to_string(discs_.size() + 1) + "/";
    for (size_t i = 0; i < disc->files().size(); ++i) {
      files_.push_back({prefix + disc->files()[i].path, int64_t(where_.size()), disc->files()[i].size});
      where_.emplace_back(discs_.size(), i);
    }
    discs_.push_back(std::move(disc));
  }
  bool empty() const { return discs_.empty(); }
  const char* format() const override { return discs_.empty() ? "" : discs_[0]->format(); }
  const std::vector<Entry>& files() const override { return files_; }
  std::shared_ptr<Source> open(const Entry& entry) override {
    if (entry.offset < 0 || size_t(entry.offset) >= where_.size()) return nullptr;
    const auto [disc, file] = where_[size_t(entry.offset)];
    return discs_[disc]->open(discs_[disc]->files()[file]);
  }

private:
  std::vector<std::unique_ptr<Container>> discs_;
  std::vector<std::pair<size_t, size_t>> where_;
  std::vector<Entry> files_;
};

// PS3 discs: stretches listed in the first sector are plain, the rest is locked sector by sector.
class Ps3Source : public BlockSource {
public:
  Ps3Source(std::shared_ptr<Source> image, const uint8_t key[16], std::vector<std::pair<uint32_t, uint32_t>> plain)
      : BlockSource(image->size(), 64 << 10, 8), image_(std::move(image)), aes_(key), plain_(std::move(plain)) {}

protected:
  bool load(int64_t number, uint8_t* out) override {
    const int64_t at = number * block_;
    const size_t length = size_t(std::min<int64_t>(block_, size_ - at));
    if (!image_->read(at, out, length)) return false;
    for (size_t i = 0; i + 2048 <= length; i += 2048) {
      const uint32_t sector = uint32_t((at + int64_t(i)) / 2048);
      bool open = false;
      for (const auto& [from, to] : plain_) open = open || (sector >= from && sector <= to);
      if (open) continue;
      uint8_t iv[16] = {};
      iv[12] = uint8_t(sector >> 24), iv[13] = uint8_t(sector >> 16), iv[14] = uint8_t(sector >> 8), iv[15] = uint8_t(sector);
      aes_.decryptCbc(iv, out + i, 2048);
    }
    return true;
  }

private:
  std::shared_ptr<Source> image_;
  Aes128 aes_;
  std::vector<std::pair<uint32_t, uint32_t>> plain_;
};

bool ps3Open(Container& disc) {
  const Entry* boot = disc.find("PS3_GAME/USRDIR/EBOOT.BIN");
  uint8_t magic[4];
  auto source = boot ? disc.open(*boot) : nullptr;
  return source && source->read(0, magic, 4) && std::memcmp(magic, "SCE\0", 4) == 0;
}

class ZstdFrames : public BlockSource {
public:
  ZstdFrames(std::shared_ptr<Source> file, int64_t size, uint32_t block, std::vector<std::pair<int64_t, uint32_t>> frames)
      // (An installable game's stretches are 32 MB each: of those only a few are kept.)
      : BlockSource(size, block, std::clamp<size_t>((64u << 20) / block, 2, 8)), file_(std::move(file)), frames_(std::move(frames)) {}

protected:
  bool load(int64_t number, uint8_t* out) override {
    if (size_t(number) >= frames_.size() || !liesIn(frames_[size_t(number)].first, frames_[size_t(number)].second, file_->size())) return false;
    std::vector<uint8_t> raw(frames_[size_t(number)].second);
    if (!file_->read(frames_[size_t(number)].first, raw.data(), raw.size())) return false;
    return !ZSTD_isError(ZSTD_decompress(out, block_, raw.data(), raw.size()));
  }

private:
  std::shared_ptr<Source> file_;
  std::vector<std::pair<int64_t, uint32_t>> frames_;
};

std::string withoutExtension(const std::string& path) {
  const size_t dot = path.find_last_of('.'), slash = path.find_last_of('/');
  return dot == std::string::npos || (slash != std::string::npos && dot < slash) ? path : path.substr(0, dot);
}

// kind: what the file's name says it is (the zip's own name or, inside one, its game's).
std::unique_ptr<Container> openImage(std::shared_ptr<Source> image, const std::string& path, int depth, std::string& why, const std::string& kind = "") {
  if (!image) return nullptr;
  if (auto inner = openZ3ds(image)) image = inner;
  std::vector<ZipEntry> entries;
  if (depth == 0 && zipEntries(*image, entries)) {
    // A zip: the biggest file in it is the game, unless it holds a game as loose files.
    bool loose = false;
    for (const auto& e : entries) loose = loose || hasSuffix(e.name, "ps3_disc.sfb") || hasSuffix(e.name, "usrdir/eboot.bin") || hasSuffix(e.name, "/default.xex") || hasSuffix(e.name, "/code/app.xml") || hasSuffix(e.name, ".cue");
    // Or a soundtrack: mostly music files.
    // Song lists, notes and pictures that come with one are not counted against it (a Game Boy set: 2 music files, 18 lists).
    size_t music = 0, beside = 0;
    for (const auto& e : entries) {
      music += packFile(e.name) || musicFile(e.name);
      const std::string kind = extensionOf(e.name);
      for (const char* k : {"m3u", "m3u8", "txt", "nfo", "png", "jpg", "jpeg", "gif", "pdf", "usflib", "psflib", "url", "sfv", "md5"}) beside += kind == k;
    }
    // A disc kept as a cue / gdi sheet with its track files (3DO, CD-i, CD32, PC Engine CD and others are shared so).
    for (const auto& e : entries) {
      const std::string kind = extensionOf(e.name);
      if ((kind != "cue" && kind != "gdi") || e.size <= 0 || e.size > (1 << 20)) continue;
      auto sheet = openZipEntry(image, e, path);
      std::string text(sheet ? size_t(sheet->size()) : 0, '\0');
      if (text.empty() || !sheet->read(0, text.data(), text.size())) continue;
      const std::string under = e.name.substr(0, e.name.find_last_of('/') + 1);
      auto named = [&](const std::string& name) -> std::shared_ptr<Source> {
        const std::string bare = name.substr(name.find_last_of('/') + 1);
        for (const auto& f : entries) {
          const std::string other = f.name.substr(f.name.find_last_of('/') + 1);
          if (f.name == under + name || (other.size() == bare.size() && std::equal(other.begin(), other.end(), bare.begin(),
              [](char a, char b) { return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b)); })))
            return openZipEntry(image, f, path);
        }
        return nullptr;
      };
      if (auto disc = openSheetText(kind, text, named)) return disc;
    }
    if (loose || (music > 0 && music * 2 > entries.size() - beside)) return openZipFiles(image, path);
    if (auto set = openBoard(image, entries, path)) return set;
    auto stFile = [](const std::string& name) { const std::string k = extensionOf(name); return k == "ipf" || k == "st" || k == "msa"; };
    if (std::count_if(entries.begin(), entries.end(), [&](const ZipEntry& e) { return stFile(e.name); }) > 1) {
      std::vector<std::pair<std::string, std::shared_ptr<Source>>> disks;
      for (const ZipEntry& e : entries) if (stFile(e.name)) disks.emplace_back(e.name, openZipEntry(image, e, path));
      if (auto game = openAtariStDisks(disks)) return game;
    }
    if (std::count_if(entries.begin(), entries.end(), [](const ZipEntry& e) { return amigaDisk(e.name); }) > 1) {
      std::vector<std::pair<std::string, std::shared_ptr<Source>>> disks;
      for (const ZipEntry& e : entries) if (amigaDisk(e.name)) disks.emplace_back(e.name, openZipEntry(image, e, path));
      if (auto game = openAmigaDisks(disks)) return game;
    }
    if (std::count_if(entries.begin(), entries.end(), [](const ZipEntry& e) { return vicPart(extensionOf(e.name)); }) > 0) {
      std::vector<std::pair<std::string, std::shared_ptr<Source>>> parts;
      for (const ZipEntry& e : entries) if (vicPart(extensionOf(e.name))) parts.emplace_back(extensionOf(e.name), openZipEntry(image, e, path));
      if (auto game = openVic20(parts)) return game;
    }
    if (dosZip(entries)) {
      auto game = openZipFiles(image, path, "DOS");
      if (game) game->notes["dos"] = std::make_shared<std::string>(dosSigns(entries));
      return game;
    }
    // (A PICO-8 cart beside the programs made from it: the cart.)
    const auto cart = [](const ZipEntry& e) { const std::string n = lowerCase(e.name); return hasSuffix(n, ".p8") || hasSuffix(n, ".p8.png") || hasSuffix(n, ".hex"); };
    const auto biggest = std::max_element(entries.begin(), entries.end(), [&](const ZipEntry& a, const ZipEntry& b) { return cart(a) != cart(b) ? cart(b) : a.size < b.size; });
    if (biggest->method != 0 && biggest->method != 8) why = "packing";
    auto inner = openZipEntry(image, *biggest, path);
    auto game = inner ? openImage(inner, "", depth + 1, why, extensionOf(biggest->name)) : nullptr;
    // A Vita game still locked to an account, or the pieces of a 3DS shop download.
    if (!game) for (const auto& e : entries) if (hasSuffix(e.name, "sce_pfs/files.db") || e.name == "tmd" || hasSuffix(e.name, "tmd.0")) why = "locked";
    return game;
  }
  uint8_t head[8] = {};
  image->read(0, head, sizeof head);
  if (std::memcmp(head, "7z\xBC\xAF\x27\x1C", 6) == 0 || std::memcmp(head, "Rar!", 4) == 0) {
    why = "archive";
    return nullptr;
  }
  if (auto disc = openWia(image)) return disc;
  if (auto disc = openNintendoPacked(image)) image = disc;
  if (auto disc = openXboxDisc(image)) return disc;
  if (auto game = openStfs(image, path)) return game;
  if (auto game = openNup(image)) return game;
  if (auto game = openSwitch(image, path)) return game;
  if (auto game = openNcch(image, 0)) return game;
  if (image->size() > 0x2040) {
    // A .cia: the content follows the certificates, ticket and title data, each on a 64-byte boundary.
    uint8_t cia[32];
    if (image->read(0, cia, sizeof cia) && le32(cia) == 0x2020) {
      int64_t at = 0x2040;
      for (int field : {8, 12, 16}) at += (int64_t(le32(cia + field)) + 63) & ~int64_t(63);
      if (auto game = openNcch(image, at)) return game;
      why = "locked";
      return nullptr;
    }
  }
  if (auto cart = openPico(image)) return cart;
  if (auto game = openArduboy(image)) return game;
  if (stDisk(*image, kind.empty() ? extensionOf(path) : kind)) {
    // (A game's other disks lie beside its first one: "Name (Europe) (Disk 1).ipf", "... (Disk B).st".)
    if (const size_t at = depth ? std::string::npos : path.rfind("Disk "); at != std::string::npos && at + 5 < path.size() && (path[at + 5] == '1' || path[at + 5] == 'A')) {
      std::vector<std::pair<std::string, std::shared_ptr<Source>>> disks{{path, image}};
      for (char k = char(path[at + 5] + 1); k <= path[at + 5] + 3; ++k) {
        std::string other = path;
        other[at + 5] = k;
        if (auto more = openFile(other)) disks.emplace_back(other, more);
        else break;
      }
      if (auto game = openAtariStDisks(disks)) return game;
    }
    return openAtariSt(image, kind.empty() ? extensionOf(path) : kind);
  }
  if (const std::string k = kind.empty() ? extensionOf(path) : kind; k == "bin" && image->size() == 0x2000) {
    uint8_t head[9];
    if (image->read(0, head, 9) && !std::memcmp(head + 4, "A0\xC3\xC2\xCD", 5)) if (auto game = openVic20({{"a0", image}})) return game;
  }
  if (const std::string k = kind.empty() ? extensionOf(path) : kind; vicPart(k)) {
    // (The other parts lie beside it under the same name.)
    std::vector<std::pair<std::string, std::shared_ptr<Source>>> parts{{k, image}};
    if (!depth && path.size() > 3) for (const char* other : {"20", "30", "40", "50", "60", "70", "80", "a0", "b0"})
      if (k != other) if (auto more = openFile(path.substr(0, path.size() - 2) + other)) parts.emplace_back(other, more);
    if (auto game = openVic20(parts)) return game;
  }
  if (const std::string k = kind.empty() ? extensionOf(path) : kind; amigaDisk("." + k)) {
    // (Its other disks lie beside it: "Name (Europe) (Disk 1).ipf", "... (Disk 1 of 3).adf".)
    AmigaDisks others;
    if (const size_t at = depth ? std::string::npos : path.rfind("Disk "); at != std::string::npos && at + 5 < path.size() && (path[at + 5] == '1' || path[at + 5] == 'A'))
      for (char d = char(path[at + 5] + 1); d <= path[at + 5] + 3; ++d) {
        std::string other = path;
        other[at + 5] = d;
        if (auto more = openFile(other)) others.emplace_back(other, more);
        else break;
      }
    if (auto disk = openAmiga(image, k, others)) return disk;
  } else if (auto disk = openAmiga(image, k)) {
    return disk;
  }
  if (auto cartridge = openCartridge(image, kind.empty() ? extensionOf(path) : kind)) return cartridge;
  if (auto cartridge = openJaguar(image, kind.empty() ? extensionOf(path) : kind)) return cartridge;
  auto plain = openContainer(image);
  if (plain && plain->find("PS3_GAME/USRDIR/EBOOT.BIN") && !ps3Open(*plain)) {
    auto disc = openPs3Disc(image, path);
    if (!disc) why = "locked";
    return disc;
  }
  return plain;
}

} // namespace

bool findWiiKey(const uint8_t* data, size_t size) {
  // Keys sit on a 4-byte boundary in anything a compiler laid out.
  for (size_t at = 0; at + 16 <= size; at += 4) {
    // Nothing plain: at least twelve different bytes, which skips almost all code and text quickly.
    uint32_t seen[8] = {};
    int kinds = 0;
    for (int i = 0; i < 16; ++i) {
      const uint8_t b = data[at + size_t(i)];
      if (!(seen[b >> 5] >> (b & 31) & 1)) seen[b >> 5] |= 1u << (b & 31), ++kinds;
    }
    if (kinds < 12) continue;
    if (setWiiKeys(data + at, 16) == 0) return true;
  }
  return false;
}

std::unique_ptr<Container> wiiFiles(const std::shared_ptr<Source>& partition, std::vector<std::shared_ptr<Source>> others) { return withPartitions(openWiiPartition(partition), partition, std::move(others)); }

std::shared_ptr<Source> openZ3ds(const std::shared_ptr<Source>& image) {
  uint8_t head[0x20];
  if (image->size() < 64 || !image->read(0, head, sizeof head) || std::memcmp(head, "Z3DS", 4) != 0) return nullptr;
  const int64_t headSize = le16(head + 10), meta = le32(head + 12), packed = int64_t(le64(head + 16)), size = int64_t(le64(head + 24));
  const int64_t start = headSize + ((meta + 15) & ~int64_t(15));
  uint8_t foot[9];
  if (size <= 0 || packed < 9 || !liesIn(start, uint64_t(packed), image->size()) || !image->read(start + packed - 9, foot, 9) || le32(foot + 5) != 0x8F92EAB1u) return nullptr;
  const uint32_t count = le32(foot);
  const size_t each = foot[4] & 0x80 ? 12 : 8;
  if (count == 0 || count > (16u << 20) || int64_t(count) * int64_t(each) > packed) return nullptr;
  std::vector<uint8_t> table(count * each);
  if (!image->read(start + packed - 9 - int64_t(table.size()), table.data(), table.size())) return nullptr;
  std::vector<std::pair<int64_t, uint32_t>> frames(count);
  int64_t at = start;
  const uint32_t block = le32(table.data() + 4);
  for (size_t i = 0; i < count; ++i) {
    frames[i] = {at, le32(table.data() + i * each)};
    at += frames[i].second;
    if (i + 1 < count && le32(table.data() + i * each + 4) != block) return nullptr;
  }
  return block && block <= (64u << 20) ? std::make_shared<ZstdFrames>(image, size, block, std::move(frames)) : nullptr;
}

std::unique_ptr<Container> openPs3Disc(const std::shared_ptr<Source>& image, const std::string& path) {
  uint8_t key[16];
  bool have = false;
  for (const std::string& name : {withoutExtension(path) + ".dkey", path + ".dkey", withoutExtension(path) + ".key"}) {
    std::ifstream in(name, std::ios::binary);
    if (path.empty() || !in) continue;
    std::string text((std::istreambuf_iterator<char>(in)), {});
    std::string hex;
    for (char c : text) if (std::isxdigit(static_cast<unsigned char>(c))) hex += c;
    if (text.size() == 16) std::memcpy(key, text.data(), 16), have = true;
    else if (hex.size() >= 32) {
      for (int i = 0; i < 16; ++i) key[i] = uint8_t(std::stoi(hex.substr(size_t(i) * 2, 2), nullptr, 16));
      have = true;
    }
    if (have) break;
  }
  uint8_t sector[2048];
  if (!have || !image->read(0, sector, sizeof sector)) return nullptr;
  const uint32_t regions = be32(sector);
  if (regions == 0 || regions > 254) return nullptr;
  std::vector<std::pair<uint32_t, uint32_t>> plain;
  for (uint32_t i = 0; i < regions; ++i) plain.emplace_back(be32(sector + 8 + i * 8), be32(sector + 12 + i * 8));
  auto disc = openIso9660(std::make_shared<Ps3Source>(image, key, std::move(plain)));
  return disc && ps3Open(*disc) ? std::move(disc) : nullptr;
}

std::unique_ptr<Container> openFolder(const std::string& path) {
  auto folder = std::make_unique<Folder>(path);
  return folder->files().empty() ? nullptr : std::move(folder);
}

// A Game Boy Advance cartridge that plays a game of the first Nintendo console (Classic NES Series, Famicom Mini) unpacks it into its memory: it is run
// for a second, and the game is taken from there. A cartridge: its parts from `at` on, `head` = the four bytes of a .nes file that say how many
// there are and on which board. A disk: its sides without what only the drive needs, `head` = up to which number files are loaded at the start.
static std::vector<uint8_t> unpackedGame(Source& cartridge, uint32_t at, uint32_t head, bool disk) {
  std::vector<uint8_t> out;
  auto rom = std::make_shared<std::vector<uint8_t>>(static_cast<size_t>(cartridge.size()));
  if (rom->size() > (32 << 20) || !cartridge.read(0, rom->data(), rom->size())) return out;
  GbaMachine machine(rom);
  if (!machine.ok()) return out;
  machine.power();
  machine.run(uint64_t(GbaMachine::kClocks));
  constexpr uint32_t kSize = 0x40000;
  auto in = [&](uint32_t a) { return a < kSize ? machine.memory(0x02000000 + a) : uint8_t(0); };
  if (!disk) {
    const size_t program = size_t(head >> 24) * 0x4000, pictures = size_t(head >> 16 & 255) * 0x2000;
    if (!program || at + program > kSize) return out;
    out = {'N', 'E', 'S', 0x1A, uint8_t(head >> 24), uint8_t(head >> 16), uint8_t(head >> 8), uint8_t(head), 0, 0, 0, 0, 0, 0, 0, 0};
    for (size_t i = 0; i < program; ++i) out.push_back(in(at + uint32_t(i)));
    // (Big games keep their pictures elsewhere; the music doesn't need them.)
    for (size_t i = 0; i < pictures; ++i) out.push_back(program + pictures <= 0x10000 ? in(at + uint32_t(program + i)) : uint8_t(0));
    return out;
  }
  // (From the maker's number on.)
  for (size_t side = 0; side < 8 && in(at) && in(at + 6) < 2 && in(at + 10) == 2 && in(at + 12) == 3; ++side) {
    std::vector<uint8_t> s = {1, '*', 'N', 'I', 'N', 'T', 'E', 'N', 'D', 'O', '-', 'H', 'V', 'C', '*'};
    for (uint32_t i = 0; i < 10; ++i) s.push_back(in(at + i));
    s.push_back(uint8_t(head));
    s.resize(56);
    s.push_back(2), s.push_back(in(at + 11));
    for (at += 12; in(at) == 3 && in(at + 8) == 4;) {
      const uint32_t size = in(at + 5) | in(at + 6) << 8;
      if (at + 9 + size > kSize) return {};
      s.insert(s.end(), {3, in(at + 1), in(at + 2)});
      s.insert(s.end(), 8, uint8_t(' '));
      for (uint32_t i = 3; i < 9; ++i) s.push_back(in(at + i));
      for (uint32_t i = 0; i < size; ++i) s.push_back(in(at + 9 + i));
      at += 9 + size;
    }
    at = (at + 3) & ~3u;
    if (s.size() > 65500) return {};
    s.resize(65500);
    out.insert(out.end(), s.begin(), s.end());
  }
  return out;
}

// Animal Crossing keeps its games of the first Nintendo console packed, and its one disk game as the drive reads it, with two bytes of checking after
// every block: both become what other copies of such games look like.
static std::shared_ptr<Source> plainGame(std::shared_ptr<Source> source) {
  uint8_t h[16];
  if (!source || !source->read(0, h, sizeof h) || std::memcmp(h, "Yaz0", 4) != 0) return source;
  std::vector<uint8_t> d = unpackedYaz0(*source, 16 << 20);
  if (d.size() < 16 || d.size() % 0x10000 || d[0] != 1 || std::memcmp(&d[1], "*NINTENDO-HVC*", 14) != 0) return d.empty() ? nullptr : bytesSource(std::move(d));
  std::vector<uint8_t> out;
  for (size_t side = 0; side < d.size(); side += 0x10000) {
    std::vector<uint8_t> s;
    size_t at = side, file = 0;
    const size_t end = side + 0x10000;
    while (at < end) {
      const size_t size = d[at] == 1 ? 56 : d[at] == 2 ? 2 : d[at] == 3 ? 16 : d[at] == 4 ? 1 + file : 0;
      if (!size || at + size + 2 > end) break;
      if (d[at] == 3) file = size_t(d[at + 13]) | size_t(d[at + 14]) << 8;
      s.insert(s.end(), d.begin() + long(at), d.begin() + long(at + size));
      at += size + 2;
    }
    s.resize(65500);
    out.insert(out.end(), s.begin(), s.end());
  }
  return bytesSource(std::move(out));
}

// Nintendo's packing for the Wii (LZH8): two trees, for bytes and lengths (9 bits a step) and for how many bits a distance has (5 bits), then the
// steps. In a tree a step leads to a pair (the low bits say how far on), and the flag beside it says whether what stands there is the answer.
static std::vector<uint8_t> unpackedLzh8(Source& file, size_t most) {
  std::vector<uint8_t> d(static_cast<size_t>(file.size()));
  if (d.size() < 16 || d.size() > most || !file.read(0, d.data(), d.size()) || d[0] != 0x40) return {};
  size_t length = d[1] | d[2] << 8 | d[3] << 16, at = 4;
  if (!length) length = d[4] | d[5] << 8 | d[6] << 16 | size_t(d[7]) << 24, at = 8;
  if (!length || length > most) return {};
  size_t bit = 0;
  const size_t all = d.size() * 8;
  bool good = true;
  const auto next = [&]() -> unsigned {
    if (bit >= all) { good = false; return 0; }
    const unsigned b = d[bit >> 3] >> (7 - (bit & 7)) & 1;
    ++bit;
    return b;
  };
  const auto tree = [&](size_t head, int width) {
    std::vector<uint16_t> t{0};
    const size_t end = (at + ((head == 2 ? size_t(d[at] | d[at + 1] << 8) : size_t(d[at])) + 1) * 4) * 8;
    if (end > all) { good = false; return t; }
    for (bit = (at + head) * 8; bit + size_t(width) <= end;) {
      unsigned v = 0;
      for (int i = 0; i < width; ++i) v = v << 1 | next();
      t.push_back(uint16_t(v));
    }
    bit = end, at = end / 8;
    return t;
  };
  const std::vector<uint16_t> steps = tree(2, 9), backs = good && at < d.size() ? tree(1, 5) : std::vector<uint16_t>();
  const auto walk = [&](const std::vector<uint16_t>& t, unsigned flag) -> unsigned {
    for (size_t k = 1; good && k < t.size();) {
      const unsigned way = next(), x = t[k];
      const size_t to = (k & ~size_t(1)) + ((x & (flag - 1) & 0x7F) + 1) * 2 + way;
      if (to >= t.size()) break;
      if (x & (flag * 2 >> way)) return t[to];
      k = to;
    }
    good = false;
    return 0;
  };
  std::vector<uint8_t> out;
  out.reserve(length);
  while (good && out.size() < length) {
    const unsigned step = walk(steps, 0x80);
    if (step < 0x100) { out.push_back(uint8_t(step)); continue; }
    const unsigned bits = walk(backs, 8);
    size_t back = bits ? 1 : 0;
    for (unsigned i = 1; i < bits; ++i) back = back << 1 | next();
    if (back >= out.size()) return {};
    for (unsigned i = 0; i < (step & 0xFF) + 3 && out.size() < length; ++i) out.push_back(out[out.size() - back - 1]);
  }
  return good ? std::move(out) : std::vector<uint8_t>();
}

// A Super Nintendo cartridge as a Wii collection keeps it (Kirby's Dream Collection, Super Mario All-Stars): "LZH8<name>.rom" with its samples beside it.
static std::shared_ptr<Source> wiiCartridge(Container& container, const std::string& path, Source& rom) {
  const std::string stem = path.substr(0, path.size() - 4);
  const size_t name = stem.find_last_of('/') + 1;
  const Entry* pcm = container.find(stem + ".pcm");
  const Entry* var = container.find(stem.substr(0, name) + stem.substr(name + 4) + ".var");
  const auto packed = pcm ? container.open(*pcm) : nullptr;
  if (!packed) return nullptr;
  const auto program = bytesSource(unpackedLzh8(rom, 16 << 20)), samples = bytesSource(unpackedLzh8(*packed, 16 << 20));
  const auto lines = var ? container.open(*var) : nullptr;
  if (program->size() < 0x8000 || samples->size() < 32) return nullptr;
  std::vector<uint8_t> whole = rejoinedCartridge(*program, *samples, lines.get());
  return whole.empty() ? nullptr : bytesSource(std::move(whole));
}

static bool packedCartridge(const std::string& path) { return path.ends_with(".rom") && path.compare(path.find_last_of('/') + 1, 4, "LZH8") == 0; }

// Games inside a game: a collection that plays cartridges (The Legend of Zelda: Collector's Edition), or small discs on a disc. In a song's path
// "<file>/@game~<from>-<size>.<kind>/" stands before the path inside that game (size 0: the whole file is the game). Each is opened once.
// Sega Genesis Collection (PlayStation 2 and PSP) keeps each old game in one file: first a table as text ("52 80 6144": entries, bytes a line, where the
// first one begins; then place, size, channels, rate, bits and name), and under "….68k.QZ" the whole cartridge: its size in four bytes, then zlib.
std::string collectedCartridge(const Entry& entry, Source& source) {
  char text[81] = {};
  int count = 0, wide = 0;
  long long base = 0;
  if (!source.read(0, text, 32) || std::sscanf(text, "%d %d %lld", &count, &wide, &base) != 3 || count < 1 || count > 2000 || wide != 80) return {};
  const char* line = std::strchr(text, '\n');
  if (!line) return {};
  const int64_t first = line + 1 - text;
  for (int i = 0; i < count; ++i) {
    long long at = 0, size = 0;
    char name[81] = {};
    if (!source.read(first + int64_t(i) * 80, text, 80) || std::sscanf(text, "%lld %lld %*d %*d %*d %80s", &at, &size, name) != 3) continue;
    std::string named = name;
    for (char& c : named) c = char(std::tolower(uint8_t(c)));
    if (!named.ends_with(".68k.qz") || size < 1024 || base + at + size > entry.size) continue;
    return entry.path + kInnerGame + std::to_string(base + at) + "-" + std::to_string(size) + ".qz";
  }
  return {};
}

std::shared_ptr<Source> uncollected(Source& source) {
  std::vector<uint8_t> packed(static_cast<size_t>(source.size()));
  if (packed.size() < 16 || packed.size() > (8 << 20) || !source.read(0, packed.data(), packed.size())) return nullptr;
  const uint32_t size = le32(packed.data());
  if (size < 0x8000 || size > (8 << 20)) return nullptr;
  std::vector<uint8_t> game(size);
  uLongf got = size;
  if (uncompress(game.data(), &got, packed.data() + 4, uLong(packed.size() - 4)) != Z_OK || got != size) return nullptr;
  return bytesSource(std::move(game));
}

std::shared_ptr<Container> innerGame(Container& container, const std::string& path, std::string& inside) {
  const size_t mark = path.find(kInnerGame), slash = mark == std::string::npos ? mark : path.find('/', mark + 7);
  if (slash == std::string::npos) return nullptr;
  const std::string here = path.substr(0, slash), key = "inner:" + here;
  inside = path.substr(slash + 1);
  {
    std::lock_guard<std::mutex> lock(container.noteLock);
    if (const auto it = container.notes.find(key); it != container.notes.end()) return std::static_pointer_cast<Container>(it->second);
  }
  long long from = 0, size = 0;
  const Entry* entry = container.find(path.substr(0, mark));
  std::string kind = extensionOf(here);
  unsigned at = 0, head = 0;
  std::shared_ptr<Source> source;
  // Where the cartridge's own emulator wants to step in, it put a byte no processor knows; after a '+' stands what the game had there:
  // the place in five digits and the bytes, a '.' between two.
  const auto putBack = [&](std::vector<uint8_t>& game) {
    const size_t dot = here.rfind('.');
    for (size_t k = here.find('+', mark); k != std::string::npos && k < dot; k = here.find('.', k + 1)) {
      const std::string one = here.substr(k + 1, here.find('.', k + 1) - k - 1);
      if (k == dot || one.size() < 7) break;
      size_t to = std::strtoul(one.substr(0, 5).c_str(), nullptr, 16) + (kind == "fds" ? 0 : 16);
      for (size_t i = 5; i + 1 < one.size() && to < game.size(); i += 2) game[to++] = uint8_t(std::strtoul(one.substr(i, 2).c_str(), nullptr, 16));
    }
  };
  if (std::sscanf(path.c_str() + mark + 7, "ram%x-%x", &at, &head) == 2) {
    const auto cartridge = entry ? container.open(*entry) : nullptr;
    std::vector<uint8_t> game = cartridge ? unpackedGame(*cartridge, at, head, kind == "fds") : std::vector<uint8_t>();
    if (game.empty()) return nullptr;
    putBack(game);
    source = bytesSource(std::move(game));
  } else {
    source = entry && std::sscanf(path.c_str() + mark + 7, "%lld-%lld", &from, &size) == 2 ? container.open(*entry) : nullptr;
    if (!source || from < 0 || size < 0 || from + size > source->size()) return nullptr;
    if (size) source = slice(source, from, size);
    if (!size) {
      if (kind == "nes" || kind == "fds") source = plainGame(source);
      else if (kind == "sfc" && packedCartridge(entry->path)) source = wiiCartridge(container, entry->path, *source);
    } else if (kind == "nes" && here.find('+', mark) != std::string::npos) {
      std::vector<uint8_t> game(static_cast<size_t>(size));
      if (!source->read(0, game.data(), game.size())) return nullptr;
      putBack(game);
      source = bytesSource(std::move(game));
    } else if (kind == "qz") {
      source = uncollected(*source);
    }
    if (kind == "qz" || kind == "sga") kind = "md";
    if (!source) return nullptr;
  }
  std::string why;
  std::shared_ptr<Container> game = withArchives(kind == "vc" ? openOldGame(source) : openImage(source, "game." + kind, 1, why, kind));
  if (!game) return nullptr;
  std::lock_guard<std::mutex> lock(container.noteLock);
  return std::static_pointer_cast<Container>(container.notes.emplace(key, std::move(game)).first->second);
}

std::vector<std::string> innerGames(Container& container) {
  std::vector<std::string> out;
  const auto& files = container.files();
  const std::string format = container.format();
  if (format == "Game Boy Advance" && files.size() == 1) {
    // Whole cartridges with their heads (Hudson's Best Collection), or one that is unpacked first: a disk tells by itself what it is.
    std::vector<uint8_t> d(static_cast<size_t>(files[0].size));
    const auto source = container.open(files[0]);
    if (!source || !source->read(0, d.data(), d.size())) return out;
    for (size_t o = 0; o + 16 < d.size(); o += 4) {
      if (std::memcmp(&d[o], "NES\x1A", 4) != 0 || !d[o + 4] || d[o + 4] > 64 || d[o + 5] > 64 || (d[o + 7] & 0x04)) continue;
      const size_t size = 16 + size_t(d[o + 4]) * 0x4000 + size_t(d[o + 5]) * 0x2000;
      if (o + size <= d.size()) out.push_back(files[0].path + kInnerGame + std::to_string(o) + "-" + std::to_string(size) + ".nes");
    }
    if (out.empty() && d.size() > 0xC0 && d[0xAC] == 'F' && !unpackedGame(*source, 0, 0x0F, true).empty()) out.push_back(files[0].path + kInnerGame + "ram0-f.fds");
    return out;
  }
  if (format != "GameCube" && format != "Wii" && format != "Nintendo DS") {
    // Sega's collections on other discs: packed cartridges (above), or plain ones (Sega Smash Pack).
    for (const Entry& e : files) {
      const std::string kind = extensionOf(e.path);
      if (kind != "sr" && kind != "sga") continue;
      const auto source = container.open(e);
      uint8_t h[4];
      if (!source) continue;
      if (kind == "sr") {
        if (std::string game = collectedCartridge(e, *source); !game.empty()) out.push_back(std::move(game));
      } else if (source->read(0x100, h, 4) && !std::memcmp(h, "SEGA", 4)) {
        out.push_back(e.path + kInnerGame + "0-0.sga");
      }
    }
    return out;
  }
  for (const Entry& e : files) {
    const std::string kind = extensionOf(e.path);
    if (format == "Nintendo DS" && kind != "nes") continue;  // (Contra 4 has the first two games in it.)
    if (format == "Wii" && packedCartridge(e.path) && e.size >= 0x8000) {
      if (container.find(e.path.substr(0, e.path.size() - 4) + ".pcm")) out.push_back(e.path + kInnerGame + "0-0.sfc");
      continue;
    }
    // (A Game Boy cartridge under its number: "DMGKYE-0.553".)
    if (format != "Nintendo DS" && e.size >= 0x8000 && e.size <= (8 << 20) && !(e.size & (e.size - 1))) {
      uint8_t g[0x150];
      const auto cartridge = container.open(e);
      if (cartridge && cartridge->read(0, g, sizeof g) && be32(g + 0x104) == 0xCEED6666u && be32(g + 0x108) == 0xCC0D000Bu) {
        out.push_back(e.path + kInnerGame + "0-0." + (g[0x143] & 0x80 ? "gbc" : "gb"));
        continue;
      }
    }
    const bool program = e.path == "&&systemdata/main.dol" || (format != "Nintendo DS" && kind == "dol"), bare = format == "Wii" && (e.path == "rom" || e.path.ends_with("/rom"));  // (the Virtual Console's Nintendo 64 cartridge)
    if (kind == "szs" && format == "GameCube" && e.size >= 0x2000) {
      // (The first bytes of something packed stand there as they are.)
      uint8_t p[32];
      const auto packed = container.open(e);
      if (!packed || !packed->read(0, p, sizeof p) || std::memcmp(p, "Yaz0", 4) != 0) continue;
      if ((p[16] & 0xF0) == 0xF0 && !std::memcmp(p + 17, "NES\x1A", 4)) out.push_back(e.path + kInnerGame + "0-0.nes");
      if (p[16] == 0xFF && !std::memcmp(p + 17, "\x01*NINTEN", 8)) out.push_back(e.path + kInnerGame + "0-0.fds");
      continue;
    }
    uint8_t h[0x110];
    if (e.size < 0x4000 || (!program && !bare && kind != "tgc" && kind != "vc" && kind != "n64" && kind != "z64" && kind != "nes" && (kind != "srl" || e.size < (1 << 20)) && kind != "md" && kind != "smd" && kind != "gen" && kind != "gba" && kind != "sfc" && kind != "smc") || e.path.rfind("&&systemdata/audiorom", 0) == 0) continue;
    const auto source = container.open(e);
    if (!source || !source->read(0, h, sizeof h)) continue;
    if (program) {
      // (A cartridge of the first Nintendo console in the program itself.)
      if (e.size > (8 << 20)) continue;
      std::vector<uint8_t> d(static_cast<size_t>(e.size));
      if (!source->read(0, d.data(), d.size())) continue;
      for (size_t o = 0; o + 16 < d.size(); o += 4) {
        if (std::memcmp(&d[o], "NES\x1A", 4) != 0 || !d[o + 4] || d[o + 4] > 64 || d[o + 5] > 64 || (d[o + 7] & 0x04)) continue;
        const size_t size = 16 + size_t(d[o + 4]) * 0x4000 + size_t(d[o + 5]) * 0x2000;
        if (o + size > d.size()) continue;
        out.push_back(e.path + kInnerGame + std::to_string(o) + "-" + std::to_string(size) + ".nes");
      }
      continue;
    }
    const bool good = kind == "srl" ? h[0xB2] == 0x96 && be32(h + 4) == 0x24FFAE51u : bare ? be32(h) == 0x80371240u : kind == "vc" ? be32(h + 0x18) == 0x5D1C9EA3u : kind == "tgc" ? be32(h) == 0xAE0F38A2u : kind == "n64" || kind == "z64" ? be32(h) == 0x80371240u : kind == "nes" ? !std::memcmp(h, "NES\x1A", 4) : kind == "gba" ? h[0xB2] == 0x96 : kind == "sfc" || kind == "smc" ? true : !std::memcmp(h + 0x100, "SEGA", 4);
    if (good) out.push_back(e.path + kInnerGame + "0-0." + (bare ? "z64" : kind == "srl" ? "gba" : kind));
  }
  return out;
}

std::unique_ptr<Container> openAny(const std::string& path, std::string& why);

std::unique_ptr<Container> openAnything(const std::string& path, std::string& why) {
  auto container = openAny(path, why);
  if (container) container->notes["path"] = std::make_shared<std::string>(path);
  return container;
}

std::unique_ptr<Container> openAny(const std::string& path, std::string& why) {
#ifdef _WIN32
  // The readers split paths at '/' only: Windows paths come in with '\' too.
  if (path.find('\\') != std::string::npos) {
    std::string forward = path;
    std::replace(forward.begin(), forward.end(), '\\', '/');
    return openAnything(forward, why);
  }
#endif
  if (folderAt(path)) {
    auto folder = openFolder(path);
    if (!folder) return nullptr;
    // An Xbox 360 game copied with its folders: the package lies somewhere inside, named by a long number.
    int tried = 0;
    for (const Entry& e : folder->files()) {
      if (e.path.find('.', e.path.find_last_of('/') + 1) != std::string::npos || e.size < 0xB000 || ++tried > 40) continue;
      if (auto game = openStfs(folder->open(e), path + "/" + e.path)) return withArchives(std::move(game));
    }
    return withArchives(std::move(folder));
  }
  const std::string kind = extensionOf(path);
  if (kind == "m3u") {
    std::ifstream list(path);
    const std::string under = path.substr(0, path.find_last_of('/') + 1);
    auto discs = std::make_unique<Discs>();
    std::string line;
    while (std::getline(list, line)) {
      while (!line.empty() && std::isspace(static_cast<unsigned char>(line.back()))) line.pop_back();
      if (line.empty() || line[0] == '#' || extensionOf(line) == "m3u") continue;  // (a list may name itself)
#ifdef _WIN32
      const bool absolute = line[0] == '/' || line[0] == '\\' || (line.size() > 1 && line[1] == ':');  // C:\... too
#else
      const bool absolute = line[0] == '/';
#endif
      if (auto disc = openAnything(absolute ? line : under + line, why)) discs->add(std::move(disc));
    }
    return discs->empty() ? nullptr : std::move(discs);
  }
  if (kind == "cue" || kind == "gdi") return withArchives(openSheet(path));
  auto image = openFile(path);
  if (!image) {
    why = "missing";
    return nullptr;
  }
  if (auto kept = openKept(image)) return kept;
  if (kind == "cdi") if (auto disc = openDiscJuggler(image)) return withArchives(std::move(disc));
  if (kind == "wbfs") {
    std::vector<std::shared_ptr<Source>> parts{image};
    for (int i = 1; i < 10; ++i) {
      auto part = openFile(path.substr(0, path.size() - 1) + std::to_string(i));
      if (!part) break;
      parts.push_back(std::move(part));
    }
    if (parts.size() > 1) image = std::make_shared<Joined>(std::move(parts));
  }
  // A lone .bin next to its sheet: the sheet knows the tracks.
  if ((kind == "bin" || kind == "img") && fileAt(withoutExtension(path) + ".cue")) {
    if (auto disc = openSheet(withoutExtension(path) + ".cue")) return withArchives(std::move(disc));
  }
  return withArchives(openImage(std::move(image), path, 0, why));
}

} // namespace gamemusic
