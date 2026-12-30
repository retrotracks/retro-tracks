#include <cstdio>
#include <cstring>
#include <map>
#include <set>

#include "internal.h"
#include "nds_packs.h"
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

// Nintendo's sound archive taken apart: the pieces a game keeps by themselves, and how they belong together.
struct LoosePieces {
  struct Piece { int64_t offset; uint32_t size; };
  struct Song { Piece at; int bank; std::string name; };
  std::vector<Song> songs;
  std::vector<std::pair<Piece, int>> banks;     // and the samples it plays
  std::vector<std::vector<Piece>> samples;      // one whole archive of samples, or the samples one by one (then `single`)
  bool single = false;
  std::string name;                             // what the archive is called when it is whole again: inside the file it comes from (identity.cpp)
};
// Three ways so far. One file with all the sequences and one with all the samples, both "how many, then where and how long", and the bank by itself
// (Rayman DS); sequence, bank and samples as files of one name, or several sequences beside one bank (America's Next Top Model, Jewel Time Deluxe);
// Nippon Ichi's archives "DSARC FL", whose songs hold all three ("DSEQ": where they are and how long; Disgaea DS).
static LoosePieces loosePieces(Source& image, const std::vector<Entry>& files) {
  using Piece = LoosePieces::Piece;
  LoosePieces out;
  auto listed = [&](const Entry& e, const char* kind, size_t within) {
    std::vector<Piece> found;
    uint8_t h[8];
    std::vector<uint8_t> list;
    if (e.size < 0x100 || !image.read(e.offset, h, sizeof h)) return found;
    const uint32_t count = le32(h);
    if (!count || count > 4000 || le32(h + 4) != 4 + count * 8 || int64_t(4 + count * 8) > e.size || !readBlock(image, e.offset + 4, count * 8, list, 1u << 20)) return found;
    for (uint32_t i = 0; i < count; ++i) {
      const int64_t at = le32(list.data() + i * 8);
      const uint32_t size = le32(list.data() + i * 8 + 4);
      if (at + size > e.size) return std::vector<Piece>();
      if (size < within + 0x20 || !image.read(e.offset + at + int64_t(within), h, 6) || std::memcmp(h, kind, 4) != 0 || h[4] != 0xFF || h[5] != 0xFE) {
        if (within) continue;
        return std::vector<Piece>();
      }
      found.push_back({e.offset + at + int64_t(within), size - uint32_t(within)});
    }
    return found;
  };
  auto stem = [](const std::string& path) { return path.substr(0, path.find_last_of('.')); };
  auto folder = [](const std::string& path) { return path.substr(0, path.rfind('/') + 1); };
  std::vector<Piece> songs, waves;
  std::vector<const Entry*> sequences, banks, archives;
  for (const Entry& e : files) {
    uint8_t h[16];
    if (e.size < 0x30 || e.size > (64 << 20) || !image.read(e.offset, h, sizeof h)) continue;
    if (h[4] == 0xFF && h[5] == 0xFE && le32(h + 8) <= e.size) {
      if (std::memcmp(h, "SSEQ", 4) == 0) sequences.push_back(&e);
      else if (std::memcmp(h, "SBNK", 4) == 0) banks.push_back(&e);
      else if (std::memcmp(h, "SWAR", 4) == 0) archives.push_back(&e);
    } else if (std::memcmp(h, "DSARC FL", 8) == 0) {
      const uint32_t count = le32(h + 8);
      std::vector<uint8_t> list;
      if (count > 20000 || !readBlock(image, e.offset + 16, count * 48, list, 1u << 20)) continue;
      for (uint32_t i = 0; i < count; ++i) {
        const uint8_t* entry = list.data() + i * 48;
        const uint32_t size = le32(entry + 40), at = le32(entry + 44);
        uint8_t s[44];
        if (int64_t(at) + size > e.size || size < 0x100 || !image.read(e.offset + at, s, sizeof s) || std::memcmp(s, "DSEQ", 4) != 0) continue;
        Piece part[3];
        bool good = true;
        for (int k = 0; k < 3; ++k) {
          // (Of the sequence it says where the data starts, 16 bytes in, but how long the whole is.)
          const int64_t from = int64_t(le32(s + 16 + k * 4)) - (k == 0 ? 16 : 0);
          part[k] = {e.offset + at + from, le32(s + 32 + k * 4)};
          uint8_t head[4];
          if (from < 0 || from + part[k].size > size || !image.read(part[k].offset, head, 4) || std::memcmp(head, k == 0 ? "SSEQ" : k == 1 ? "SBNK" : "SWAR", 4) != 0) good = false;
        }
        if (!good) continue;
        const char* text = reinterpret_cast<const char*>(entry);
        out.songs.push_back({part[0], int(out.banks.size()), stem(std::string(text, strnlen(text, 40)))});
        out.banks.push_back({part[1], int(out.samples.size())});
        out.samples.push_back({part[2]});
        if (out.name.empty()) out.name = e.path + "/songs";
      }
    } else if (songs.empty() && !(songs = listed(e, "SSEQ", 36)).empty()) {
      if (out.name.empty()) out.name = e.path + "/songs";
    } else if (waves.empty()) {
      waves = listed(e, "SWAV", 0);
    }
  }
  if (!out.songs.empty()) return out;
  if (!songs.empty() && !waves.empty() && banks.size() == 1) {
    for (const Piece& s : songs) out.songs.push_back({s, 0, ""});
    out.banks.push_back({{banks[0]->offset, uint32_t(banks[0]->size)}, 0});
    out.samples.push_back(waves), out.single = true;
    return out;
  }
  if (sequences.empty()) return out;
  std::map<std::string, int> known;
  for (const Entry* bank : banks) {
    for (const Entry* archive : archives) {
      if (stem(archive->path) != stem(bank->path)) continue;
      known[stem(bank->path)] = int(out.banks.size());
      out.banks.push_back({{bank->offset, uint32_t(bank->size)}, int(out.samples.size())});
      out.samples.push_back({{archive->offset, uint32_t(archive->size)}});
      break;
    }
  }
  std::set<std::string> own;
  for (const Entry* s : sequences) if (known.count(stem(s->path))) own.insert(stem(s->path));
  for (const Entry* s : sequences) {
    int bank = -1;
    if (const auto it = known.find(stem(s->path)); it != known.end()) bank = it->second;
    // (The bank beside it that is nobody's own; of several the one with the most samples.)
    else for (const auto& [path, i] : known) {
      if (folder(path) == folder(s->path) && !own.count(path) && (bank < 0 || out.samples[size_t(i)][0].size > out.samples[size_t(bank)][0].size)) bank = i;
    }
    if (bank >= 0) out.songs.push_back({{s->offset, uint32_t(s->size)}, bank, stem(s->path).substr(folder(s->path).size())});
  }
  if (!out.songs.empty()) out.name = sequences[0]->path + "/songs";
  return out;
}
// The archive as the game's own tools would have packed it, or nothing.
static std::vector<uint8_t> joinSdat(Source& image, const LoosePieces& loose) {
  std::vector<uint8_t> out;
  int64_t whole = 0;
  for (const auto& s : loose.songs) whole += s.at.size;
  for (const auto& b : loose.banks) whole += b.first.size;
  for (const auto& w : loose.samples) for (const auto& p : w) whole += p.size;
  if (loose.songs.empty() || loose.banks.empty() || loose.songs.size() > 4000 || whole > (48 << 20)) return out;
  auto w16 = [&](uint32_t v) { out.push_back(uint8_t(v)), out.push_back(uint8_t(v >> 8)); };
  auto w32 = [&](uint32_t v) { w16(v & 0xFFFF), w16(v >> 16); };
  auto text = [&](const char* s) { out.insert(out.end(), s, s + 4); };
  auto put = [&](size_t at, uint32_t v) { for (int i = 0; i < 4; ++i) out[at + size_t(i)] = uint8_t(v >> 8 * i); };
  auto align = [&] { while (out.size() % 4) out.push_back(0); };
  auto copy = [&](int64_t from, size_t size) {
    const size_t at = out.size();
    out.resize(at + size);
    if (!image.read(from, out.data() + at, size)) std::fill(out.begin() + long(at), out.end(), uint8_t(0));
    align();
  };
  const uint32_t songs = uint32_t(loose.songs.size()), banks = uint32_t(loose.banks.size()), archives = uint32_t(loose.samples.size()), count = songs + banks + archives;
  text("SDAT"), w32(0x0100FEFF), w32(0), w16(0x40), w16(4);
  while (out.size() < 0x40) out.push_back(0);
  // The songs' names.
  const size_t names = out.size();
  text("SYMB"), w32(0);
  for (int i = 0; i < 14; ++i) w32(0);
  put(names + 8, uint32_t(out.size() - names));
  w32(songs);
  const size_t where = out.size();
  for (uint32_t i = 0; i < songs; ++i) w32(0);
  for (uint32_t i = 0; i < songs; ++i) {
    const std::string name = loose.songs[i].name.empty() ? "Song " + std::to_string(i + 1) : loose.songs[i].name;
    put(where + i * 4, uint32_t(out.size() - names));
    out.insert(out.end(), name.begin(), name.end()), out.push_back(0);
  }
  align();
  const size_t none = out.size();
  w32(0);
  for (size_t i = 1; i < 8; ++i) put(names + 8 + i * 4, uint32_t(none - names));
  put(names + 4, uint32_t(out.size() - names)), put(0x10, uint32_t(names)), put(0x14, uint32_t(out.size() - names));
  // What there is: the sequences (their file, bank and volume), the banks, the samples.
  const size_t info = out.size();
  text("INFO"), w32(0);
  for (int i = 0; i < 14; ++i) w32(0);
  auto record = [&](int which, uint32_t n, uint32_t each) {
    put(info + 8 + size_t(which) * 4, uint32_t(out.size() - info));
    w32(n);
    const uint32_t first = uint32_t(out.size() - info) + n * 4;
    for (uint32_t i = 0; i < n; ++i) w32(first + i * each);
  };
  record(0, songs, 12);
  for (uint32_t i = 0; i < songs; ++i) w16(i), w16(0), w16(uint32_t(loose.songs[i].bank)), w16(0x407F), w16(0x0040), w16(0);
  record(1, 0, 0);
  record(2, banks, 12);
  for (uint32_t i = 0; i < banks; ++i) w16(songs + i), w16(0), w16(uint32_t(loose.banks[i].second)), w16(0xFFFF), w16(0xFFFF), w16(0xFFFF);
  record(3, archives, 4);
  for (uint32_t i = 0; i < archives; ++i) w16(songs + banks + i), w16(0);
  for (int i = 4; i < 8; ++i) record(i, 0, 0);
  put(info + 4, uint32_t(out.size() - info)), put(0x18, uint32_t(info)), put(0x1C, uint32_t(out.size() - info));
  const size_t list = out.size();
  text("FAT "), w32(12 + count * 16), w32(count);
  for (uint32_t i = 0; i < count * 4; ++i) w32(0);
  put(0x20, uint32_t(list)), put(0x24, uint32_t(out.size() - list));
  const size_t all = out.size();
  text("FILE"), w32(0), w32(count), w32(0);
  auto file = [&](uint32_t n, size_t from) { put(list + 12 + n * 16, uint32_t(from)), put(list + 16 + n * 16, uint32_t(out.size() - from)); };
  for (uint32_t i = 0; i < songs + banks; ++i) {
    const auto& piece = i < songs ? loose.songs[i].at : loose.banks[i - songs].first;
    const size_t from = out.size();
    copy(piece.offset, piece.size), file(i, from);
  }
  for (uint32_t i = 0; i < archives; ++i) {
    const auto& waves = loose.samples[i];
    const size_t from = out.size();
    if (!loose.single) {
      copy(waves[0].offset, waves[0].size);
    } else {
      text("SWAR"), w32(0x0100FEFF), w32(0), w16(16), w16(1), text("DATA"), w32(0);
      for (int k = 0; k < 8; ++k) w32(0);
      w32(uint32_t(waves.size()));
      const size_t offsets = out.size();
      for (size_t k = 0; k < waves.size(); ++k) w32(0);
      for (size_t k = 0; k < waves.size(); ++k) put(offsets + k * 4, uint32_t(out.size() - from)), copy(waves[k].offset + 0x18, waves[k].size - 0x18);
      put(from + 8, uint32_t(out.size() - from)), put(from + 20, uint32_t(out.size() - from - 16));
    }
    file(songs + banks + i, from);
  }
  put(all + 4, uint32_t(out.size() - all)), put(0x28, uint32_t(all)), put(0x2C, uint32_t(out.size() - all)), put(8, uint32_t(out.size()));
  return out;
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
  std::vector<MadeFile> made = dsMadeFiles(image, files);
  if (std::none_of(files.begin(), files.end(), [](const Entry& e) { return e.path.size() > 5 && e.path.compare(e.path.size() - 5, 5, ".sdat") == 0; })) {
    const LoosePieces loose = loosePieces(*image, files);
    if (auto joined = joinSdat(*image, loose); !joined.empty()) {
      const std::shared_ptr<Source> whole = bytesSource(std::move(joined));
      made.push_back({loose.name + ".sdat", whole->size(), [whole] { return whole; }});
    }
  }
  if (!made.empty()) {
    // (These files lie at "-1", "-2"...: their number in the list.)
    for (size_t i = 0; i < made.size(); ++i) files.push_back({made[i].path, -1 - int64_t(i), made[i].size});
    return std::make_unique<ListedContainer>("Nintendo DS", image, std::move(files), [image, made = std::move(made)](const Entry& e) -> std::shared_ptr<Source> {
      return e.offset < 0 ? made[size_t(-1 - e.offset)].open() : slice(image, e.offset, e.size);
    }, image);
  }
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
