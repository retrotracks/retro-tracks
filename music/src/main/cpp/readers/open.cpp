// The way in: a game by its path, whatever it is packed as.
#include "readers.h"
#include "boards.h"
#include "dos.h"
#include "amiga.h"
#include "pico8.h"

#include <dirent.h>
#include <sys/stat.h>
#include <zstd.h>

#include <algorithm>
#include <cstring>
#include <fstream>

#include "../gamemusic/aes.h"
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
    const auto cart = [](const ZipEntry& e) { const std::string n = lowerCase(e.name); return hasSuffix(n, ".p8") || hasSuffix(n, ".p8.png"); };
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
  if (auto disk = openAmiga(image, kind.empty() ? extensionOf(path) : kind)) return disk;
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

std::unique_ptr<Container> wiiFiles(const std::shared_ptr<Source>& partition) { return openWiiPartition(partition); }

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
