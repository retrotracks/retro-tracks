// Archives games keep their sound in: CRI's AFS, CPK and CVM, and Audiokinetic's packages. Only the lists are read;
// the sound files themselves lie in them unpacked.
#include "readers.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <map>
#include <set>
#include <mutex>
#include <unordered_map>

namespace gamemusic {

namespace {

// What a nameless file is, from its first bytes.
const char* sniff(Source& source, int64_t at, int64_t size) {
  uint8_t h[16];
  if (size < 16 || !source.read(at, h, sizeof h)) return "";
  auto is = [&](const char* text, size_t n) { return std::memcmp(h, text, n) == 0; };
  if (h[0] == 0x80 && h[1] == 0 && be16(h + 2) >= 8 && be16(h + 2) < 0x2000) return h[4] == 0x10 || h[4] == 0x11 ? ".ahx" : ".adx";
  if (is("AIXF", 4)) return ".aix";
  if (is("HCA", 4) || (h[0] & 0x7F) == 'H' && (h[1] & 0x7F) == 'C' && (h[2] & 0x7F) == 'A') return ".hca";
  if (is("AFS2", 4)) return ".awb";
  if (is("@UTF", 4)) return ".acb";
  if (is("RIFF", 4) || is("RIFX", 4)) return ".wav";
  if (is("OggS", 4)) return ".ogg";
  if (is("VAGp", 4)) return ".vag";
  if (is("FSB", 3)) return ".fsb";
  if (is("RSTM", 4)) return ".brstm";
  if (is("AFS", 3)) return ".afs";
  return "";
}

// No file's name is longer than this: a damaged table of names would else give millions of endless ones.
constexpr size_t kLongestName = 1024;

// Nintendo's packing (Yaz0): a flag byte for eight steps, each a byte as it is or a copy from up to 4 KB back.
std::vector<uint8_t> unYaz0(Source& file, size_t most) {
  std::vector<uint8_t> packed;
  const int64_t size = file.size();
  if (size < 16 || size > (64 << 20)) return {};
  packed.resize(size_t(size));
  if (!file.read(0, packed.data(), packed.size()) || std::memcmp(packed.data(), "Yaz0", 4) != 0) return {};
  const size_t length = be32(&packed[4]);
  if (length == 0 || length > most) return {};
  std::vector<uint8_t> out;
  out.reserve(length);
  size_t at = 16;
  while (out.size() < length && at < packed.size()) {
    const uint8_t flags = packed[at++];
    for (int bit = 0; bit < 8 && out.size() < length; ++bit) {
      if (flags & (0x80 >> bit)) {
        if (at >= packed.size()) return {};
        out.push_back(packed[at++]);
        continue;
      }
      if (at + 2 > packed.size()) return {};
      const int b1 = packed[at], b2 = packed[at + 1];
      at += 2;
      const size_t back = size_t((b1 & 15) << 8 | b2) + 1;
      size_t count = size_t(b1 >> 4);
      if (count == 0) {
        if (at >= packed.size()) return {};
        count = size_t(packed[at++]) + 0x12;
      } else {
        count += 2;
      }
      if (back > out.size()) return {};
      for (size_t i = 0; i < count && out.size() < length; ++i) out.push_back(out[out.size() - back]);
    }
  }
  return out.size() == length ? std::move(out) : std::vector<uint8_t>();
}

// Nintendo's GameCube archives (RARC): folders of files, with a table of names.
void addRarc(const std::vector<uint8_t>& d, const std::string& path, std::vector<Entry>& inside) {
  if (d.size() < 0x40 || std::memcmp(d.data(), "RARC", 4) != 0) return;
  auto u32 = [&](size_t at) { return at + 4 <= d.size() ? be32(&d[at]) : 0u; };
  auto u16 = [&](size_t at) { return at + 2 <= d.size() ? uint32_t(d[at] << 8 | d[at + 1]) : 0u; };
  const size_t data = size_t(u32(0x0C)) + 0x20, nodes = size_t(u32(0x24)) + 0x20, files = size_t(u32(0x2C)) + 0x20;
  const size_t names = size_t(u32(0x34)) + 0x20;
  const uint32_t nodeCount = u32(0x20), fileCount = u32(0x28);
  if (nodeCount == 0 || nodeCount > 65536 || fileCount > 1000000) return;
  auto name = [&](size_t at) -> std::string {
    if (names + at >= d.size()) return {};
    const char* text = reinterpret_cast<const char*>(&d[names + at]);
    return std::string(text, strnlen(text, std::min(kLongestName, d.size() - names - at)));
  };
  std::vector<std::pair<uint32_t, std::string>> todo{{0, path + "/"}};
  std::set<uint32_t> seen;
  while (!todo.empty() && inside.size() < 100000) {
    const auto [node, folder] = todo.back();
    todo.pop_back();
    if (node >= nodeCount || !seen.insert(node).second) continue;
    const size_t n = nodes + size_t(node) * 16;
    const uint32_t count = u16(n + 10), first = u32(n + 12);
    for (uint32_t k = 0; k < count && first + k < fileCount; ++k) {
      const size_t f = files + size_t(first + k) * 20;
      const std::string own = name(u16(f + 6));
      if (own.empty() || own == "." || own == "..") continue;
      if (f + 20 > d.size()) break;
      if (d[f + 4] & 2) {
        if (!seen.count(u32(f + 8)) && folder.size() < 4096 && todo.size() < 100000) todo.emplace_back(u32(f + 8), folder + own + "/");
      }
      else if (uint64_t(data) + u32(f + 8) + u32(f + 12) <= d.size() && u32(f + 12) > 0) inside.push_back({folder + own, int64_t(data + u32(f + 8)), int64_t(u32(f + 12))});
    }
  }
}

// The Wii's archives (U8): one list of nodes, folders naming the node after their last.
void addU8(const std::vector<uint8_t>& d, const std::string& path, std::vector<Entry>& inside) {
  if (d.size() < 0x20 || be32(d.data()) != 0x55AA382Du) return;
  const size_t root = be32(&d[4]);
  if (root + 12 > d.size()) return;
  const uint32_t count = be32(&d[root + 8]);
  if (count == 0 || count > 1000000 || root + size_t(count) * 12 > d.size()) return;
  const size_t names = root + size_t(count) * 12;
  auto name = [&](uint32_t at) -> std::string {
    if (names + at >= d.size()) return {};
    const char* text = reinterpret_cast<const char*>(&d[names + at]);
    return std::string(text, strnlen(text, std::min(kLongestName, d.size() - names - at)));
  };
  std::vector<std::pair<uint32_t, std::string>> parents{{count, path + "/"}};
  for (uint32_t i = 1; i < count; ++i) {
    while (parents.size() > 1 && i >= parents.back().first) parents.pop_back();
    const uint8_t* e = &d[root + size_t(i) * 12];
    const std::string own = name(be32(e) & 0xFFFFFF);
    if (e[0] == 1) {
      const uint32_t next = be32(e + 8);
      if (next <= i || next > count || parents.size() > 100) return;
      parents.emplace_back(next, parents.back().second + own + "/");
    } else if (uint64_t(be32(e + 4)) + be32(e + 8) <= d.size() && be32(e + 8) > 0) {
      inside.push_back({parents.back().second + own, int64_t(be32(e + 4)), int64_t(be32(e + 8))});
    }
  }
}

void addAfs(Source& file, const std::string& path, std::vector<Entry>& inside) {
  uint8_t head[8];
  if (!file.read(0, head, sizeof head) || std::memcmp(head, "AFS", 3) != 0 || head[3] > 0x20) return;
  const uint32_t count = le32(head + 4);
  if (count == 0 || count > 65536) return;
  std::vector<uint8_t> table(size_t(count + 1) * 8);
  if (!file.read(8, table.data(), table.size())) return;
  // Names sit in a list of their own, its place right after the table or just before the first file.
  std::vector<uint8_t> names;
  for (int64_t at : {int64_t(8) + int64_t(count) * 8, int64_t(le32(table.data())) - 8}) {
    uint8_t where[8];
    if (at < 8 || !file.read(at, where, 8)) continue;
    const int64_t start = le32(where), size = le32(where + 4);
    if (start == 0 || size < int64_t(count) * 48 || start + int64_t(count) * 48 > file.size()) continue;
    names.resize(size_t(count) * 48);
    if (!file.read(start, names.data(), names.size())) names.clear();
    break;
  }
  // A name given to more than one file (Battle Stadium D.O.N calls every song "gc") gets the file's number too from its
  // second use on, or all but the first would be lost (the first keeps its name, as the database knows it).
  auto givenName = [&](uint32_t i) -> std::string {
    if (names.empty()) return {};
    const char* text = reinterpret_cast<const char*>(names.data() + size_t(i) * 48);
    std::string given(text, strnlen(text, 32));
    if (given.empty() || !std::all_of(given.begin(), given.end(), [](char c) { return static_cast<unsigned char>(c) >= 0x20; })) given.clear();
    return given;
  };
  std::map<std::string, int> uses;
  for (uint32_t i = 0; i < count; ++i) {
    const int64_t at = le32(table.data() + i * 8), size = le32(table.data() + i * 8 + 4);
    if (at == 0 || size < 0x800 || at + size > file.size()) continue;
    char number[16];
    std::snprintf(number, sizeof number, "%05u", i);
    std::string name = number;
    if (const std::string given = givenName(i); !given.empty()) name = uses[given]++ ? given + "_" + number : given;
    const char* kind = sniff(file, at, size);
    if (*kind && !hasSuffix(name, kind)) name += kind;
    inside.push_back({path + "/" + name, at, size});
  }
}

// Radical's "RADCORE CEMENT LIBRARY" (.rcf: The Simpsons Hit & Run and Road Rage, Hulk, Dark Summit, Tetris Worlds, Crash
// Tag Team Racing): at 0x2C where the list is; the list is how many files, where their names are, how long they are,
// four bytes more, then for each a hash of its name, its place and size (sorted by the hash). The names (each its length, itself and four bytes more) come in
// the order the files lie in, so the n-th name is the n-th file by place. The list's numbers are in the console's
// order (high byte first on the GameCube), the names' always low byte first.
void addRcf(Source& file, const std::string& path, std::vector<Entry>& inside) {
  uint8_t head[0x30];
  if (!file.read(0, head, sizeof head) || std::memcmp(head, "RADCORE CEMENT LIBRARY", 22) != 0) return;
  for (const bool big : {true, false}) {
    auto u32 = [big](const uint8_t* p) { return big ? be32(p) : le32(p); };
    const int64_t list = u32(head + 0x2C) ? u32(head + 0x2C) : u32(head + 0x24);
    uint8_t top[12];
    if (list < 0x30 || !file.read(list, top, sizeof top)) continue;
    const uint32_t count = u32(top), namesAt = u32(top + 4);
    if (count == 0 || count > 200000 || list + 16 + int64_t(count) * 12 > file.size()) continue;
    std::vector<uint8_t> table(size_t(count) * 12);
    if (!file.read(list + 16, table.data(), table.size())) continue;
    std::vector<std::pair<int64_t, int64_t>> places;
    bool fits = true;
    for (uint32_t i = 0; i < count && fits; ++i) {
      const int64_t at = u32(table.data() + i * 12 + 4), size = u32(table.data() + i * 12 + 8);
      fits = at > list && at + size <= file.size();
      places.emplace_back(at, size);
    }
    if (!fits) continue;
    std::sort(places.begin(), places.end());
    std::vector<std::string> names;
    std::vector<uint8_t> text(size_t(std::min<int64_t>(file.size() - std::min<int64_t>(file.size(), namesAt), int64_t(count) * 300 + 8)));
    if (namesAt > list && !text.empty() && file.read(namesAt, text.data(), text.size()) && le32(text.data()) == count) {
      for (size_t at = 8; names.size() < count && at + 4 <= text.size();) {
        const uint32_t length = le32(text.data() + at);
        if (length == 0 || length > 255 || at + 4 + length > text.size()) break;
        std::string name(reinterpret_cast<const char*>(text.data() + at + 4), strnlen(reinterpret_cast<const char*>(text.data() + at + 4), length));
        std::replace(name.begin(), name.end(), '\\', '/');
        names.push_back(name);
        at += 4 + length + 4;
      }
    }
    if (names.size() != count) names.clear();
    for (uint32_t i = 0; i < count; ++i) {
      if (places[i].second < 0x800) continue;
      char number[16];
      std::snprintf(number, sizeof number, "%05u", i);
      std::string name = names.empty() ? number : names[i];
      if (names.empty()) {
        const char* kind = sniff(file, places[i].first, places[i].second);
        name += kind;
      }
      inside.push_back({path + "/" + name, places[i].first, places[i].second});
    }
    return;
  }
}

// Blitz Games' packages (.gcp on the GameCube: Bratz, Zapper, Taz: Wanted, Fairly OddParents, SpongeBob, Pac-Man World 3,
// Bad Boys; .rev on the Wii: Bratz, SpongeBob, The Biggest Loser, House of the Dead: Overkill, Karaoke Revolution, iCarly,
// All Star Karate, Tak): four bytes of their own, then (high byte first) the unit places are counted in, how many files, at 0x10
// the list's place, at 0x28 and 0x2C the names' place and size, at 0x30 the list's size. Each file in the list: its
// place, a hash, its size, where its name starts. A song is a .wav header and a .wav.str beside it, which vgmstream
// knows as a pair.
void addBlitz(Source& file, const std::string& path, std::vector<Entry>& inside) {
  uint8_t head[0x34];
  if (!file.read(0, head, sizeof head)) return;
  // (Each file 32 bytes, or 20 in later ones without the times: All Star Karate. The list's size tells which.)
  const int64_t unit = be32(head + 4), count = be32(head + 12), list = be32(head + 0x10) * unit, namesAt = be32(head + 0x28) * unit, namesSize = be32(head + 0x2C);
  const int64_t step = count > 0 && be32(head + 0x30) == uint32_t(count * 0x14) ? 0x14 : 0x20;
  if (unit < 0x10 || unit > 0x10000 || (unit & (unit - 1)) || count < 1 || count > 100000 || be32(head + 0x30) != uint32_t(count * step)) return;
  if (list < 0x34 || list + count * step > file.size() || namesAt < 0x34 || namesSize < 2 || namesSize > (8 << 20) || namesAt + namesSize > file.size()) return;
  std::vector<uint8_t> table(size_t(count * step)), names(size_t(namesSize) + 1, 0);
  if (!file.read(list, table.data(), table.size()) || !file.read(namesAt, names.data(), size_t(namesSize))) return;
  for (int64_t i = 0; i < count; ++i) {
    const uint8_t* e = table.data() + i * step;
    const int64_t at = be32(e) * unit, size = be32(e + 8), name = be32(e + 12);
    if (size <= 0 || at + size > file.size() || name >= namesSize) continue;
    const char* text = reinterpret_cast<const char*>(names.data() + name);
    const std::string given(text, strnlen(text, kLongestName));
    if (given.empty() || given.find("..") != std::string::npos || hasSuffix(given, ".sys")) continue;
    inside.push_back({path + "/" + given, at, size});
  }
}

// Terminal Reality's POD2 and POD3 (.pod: BloodRayne, RoadKill, Blowout; 4x4 Evo 2 has POD2), low byte first: at 0x58
// how many files; the list at 0x60 (POD2) or where 0x108 says (POD3); each file 20 bytes (where its name starts, its
// size, its place, a time, a sum), the names right after the list.
void addPod3(Source& file, const std::string& path, std::vector<Entry>& inside) {
  uint8_t head[0x10C];
  if (!file.read(0, head, sizeof head) || std::memcmp(head, "POD", 3) != 0 || !std::strchr("2345", head[3]) || !head[3]) return;
  // POD4 and POD5 (Terminal Reality's later games: ABC Wipeout, Captain America: Super Soldier (Wii)) add each file's
  // unpacked size, a date and a check: 28 bytes a file. Packed ones are left out.
  const bool later = head[3] == '4' || head[3] == '5';
  const int64_t step = later ? 28 : 20;
  const int64_t count = le32(head + 0x58), list = head[3] == '2' ? 0x60 : le32(head + 0x108);
  if (count < 1 || count > 200000 || list < 0x60 || list + count * step > file.size()) return;
  std::vector<uint8_t> table(size_t(count * step));
  const int64_t namesAt = list + count * step, namesSize = std::min<int64_t>(file.size() - namesAt, count * 256);
  std::vector<uint8_t> names(size_t(std::max<int64_t>(0, namesSize)) + 1, 0);
  if (!file.read(list, table.data(), table.size()) || !file.read(namesAt, names.data(), names.size() - 1)) return;
  for (int64_t i = 0; i < count; ++i) {
    const uint8_t* e = table.data() + i * step;
    const int64_t name = le32(e), size = le32(e + 4), at = le32(e + 8);
    if (later && int64_t(le32(e + 12)) != size) continue;
    if (name >= namesSize || size <= 0 || at + size > file.size()) continue;
    const char* text = reinterpret_cast<const char*>(names.data() + name);
    std::string given(text, strnlen(text, kLongestName));
    std::replace(given.begin(), given.end(), '\\', '/');
    if (!given.empty()) inside.push_back({path + "/" + given, at, size});
  }
}

// Midway's .jbc banks (NHL Hitz, MLB SlugFest): a small list, then whole "GCub" songs (head 0x60 bytes: channels, rate,
// sound size, each channel's DSP coefficients) one after another, each head starting 0x60 bytes before a 4 KB boundary.
void addGcubs(Source& file, const std::string& path, std::vector<Entry>& inside) {
  std::vector<uint8_t> chunk(1 << 20);
  int found = 0;
  for (int64_t at = 0; at < file.size() && found < 4096;) {
    const int64_t want = std::min<int64_t>(chunk.size(), file.size() - at);
    if (want < 0x60 || !file.read(at, chunk.data(), size_t(want))) break;
    int64_t next = at + want - 0x60 + 0x20;
    for (int64_t i = 0; i + 0x60 <= want; i += 0x20) {
      const uint8_t* h = chunk.data() + i;
      if (std::memcmp(h, "GCub", 4) != 0) continue;
      const uint32_t channels = be32(h + 4), rate = be32(h + 8), size = be32(h + 12);
      if (channels < 1 || channels > 2 || rate < 8000 || rate > 48000 || size == 0 || at + i + 0x60 + size > file.size()) continue;
      char name[16];
      std::snprintf(name, sizeof name, "/%03d.gcub", ++found);
      inside.push_back({path + name, at + i, 0x60 + int64_t(size)});
      next = (at + i + 0x60 + size + 0x1F) / 0x20 * 0x20;
      break;
    }
    at = std::max(next, at + 0x20);
  }
}

// Yuke's packs (.mpq starting "MPQ\0": WWE Day of Reckoning, WrestleMania XIX, high byte first): at 0x0C how many
// files, from 0x10 where each starts and where the last ends. The entrance themes are YDSP streams inside.
void addYukes(Source& file, const std::string& path, std::vector<Entry>& inside) {
  uint8_t head[0x10];
  if (!file.read(0, head, sizeof head) || std::memcmp(head, "MPQ\0", 4) != 0) return;
  const int64_t count = be32(head + 12);
  if (count < 1 || count > 100000) return;
  std::vector<uint8_t> list(size_t(count + 1) * 4);
  if (!file.read(0x10, list.data(), list.size())) return;
  for (int64_t i = 0; i < count; ++i) {
    const int64_t at = be32(list.data() + i * 4), end = be32(list.data() + i * 4 + 4);
    if (at < 0x10 || end <= at || end > file.size() || end - at < 0x800) continue;
    uint8_t magic[4];
    if (!file.read(at, magic, 4)) continue;
    const char* kind = std::memcmp(magic, "YDSP", 4) == 0 ? "ydsp" : std::memcmp(magic, "THP\0", 4) == 0 ? "thp" : "bin";
    char name[24];
    std::snprintf(name, sizeof name, "/%03d.%s", int(i + 1), kind);
    inside.push_back({path + name, at, end - at});
  }
}

// CRI's tables: a list of columns, then rows of values.
class Utf {
public:
  bool read(Source& file, int64_t at, int64_t size) {
    if (size < 32 || size > (256 << 20) || !liesIn(at, uint64_t(size), file.size())) return false;
    data_.resize(size_t(size));
    return file.read(at, data_.data(), data_.size()) && parse();
  }
  // A table kept inside this one.
  bool table(uint32_t row, const char* name, Utf& out) const {
    const uint8_t* v;
    int type;
    if (!value(row, name, v, type) || type != 11) return false;
    const size_t at = 8 + size_t(be32(data_.data() + 16)) + be32(v), size = be32(v + 4);
    if (size < 32 || at + size > data_.size()) return false;
    out.data_.assign(data_.begin() + int64_t(at), data_.begin() + int64_t(at + size));
    return out.parse();
  }
  bool parse() {
    if (std::memcmp(data_.data(), "@UTF", 4) != 0) {
      uint32_t k = 0x5F;
      for (auto& b : data_) b ^= uint8_t(k), k = (k * 0x15) & 0xFF;
      if (std::memcmp(data_.data(), "@UTF", 4) != 0) return false;
    }
    const uint8_t* p = data_.data() + 8;
    const size_t length = data_.size() - 8;
    if (length < 24) return false;
    rows_ = be16(p + 2);
    strings_ = be32(p + 4);
    const uint32_t columns = be16(p + 16);
    width_ = be16(p + 18);
    count_ = be32(p + 20);
    size_t at2 = 24;
    size_t offset = 0;
    for (uint32_t c = 0; c < columns; ++c) {
      if (at2 + 5 > length) return false;
      const uint8_t flags = p[at2];
      Column column;
      column.name = text(be32(p + at2 + 1));
      column.type = flags & 0x0F;
      at2 += 5;
      const size_t bytes = sizeOf(column.type);
      const int storage = flags & 0xF0;
      if (storage == 0x30) column.at = int64_t(at2), column.fixed = true, at2 += bytes;
      else if (storage == 0x50) column.at = int64_t(offset), offset += bytes;
      else column.at = -1;
      columns_.push_back(column);
    }
    return true;
  }
  uint32_t count() const { return count_; }
  uint64_t number(uint32_t row, const char* name) const {
    const uint8_t* v;
    int type;
    if (!value(row, name, v, type)) return 0;
    switch (type) {
      case 0: case 1: return v[0];
      case 2: case 3: return be16(v);
      case 4: case 5: return be32(v);
      case 6: case 7: return be64(v);
      default: return 0;
    }
  }
  std::string text(uint32_t row, const char* name) const {
    const uint8_t* v;
    int type;
    return value(row, name, v, type) && type == 10 ? text(be32(v)) : std::string();
  }

private:
  struct Column {
    std::string name;
    int type = 0;
    int64_t at = -1;
    bool fixed = false;
  };
  static size_t sizeOf(int type) {
    static const size_t sizes[12] = {1, 1, 2, 2, 4, 4, 8, 8, 4, 8, 4, 8};
    return type < 12 ? sizes[type] : 0;
  }
  bool value(uint32_t row, const char* name, const uint8_t*& v, int& type) const {
    for (const Column& c : columns_) {
      if (c.name != name || c.at < 0) continue;
      const size_t at = 8 + (c.fixed ? size_t(c.at) : size_t(rows_) + size_t(row) * width_ + size_t(c.at));
      if (at + sizeOf(c.type) > data_.size()) return false;
      v = data_.data() + at;
      type = c.type;
      return true;
    }
    return false;
  }
  std::string text(uint32_t at) const {
    const size_t start = 8 + size_t(strings_) + at;
    if (start >= data_.size()) return {};
    const char* p = reinterpret_cast<const char*>(data_.data() + start);
    return std::string(p, strnlen(p, std::min(kLongestName, data_.size() - start)));
  }
  std::vector<uint8_t> data_;
  std::vector<Column> columns_;
  uint32_t rows_ = 0, strings_ = 0, width_ = 0, count_ = 0;
};

bool cpkTable(Source& file, int64_t at, Utf& table) {
  uint8_t head[16];
  return at > 0 && file.read(at, head, sizeof head) && table.read(file, at + 16, int64_t(le64(head + 8)));
}

void addCpk(Source& file, const std::string& path, std::vector<Entry>& inside) {
  uint8_t head[16];
  if (!file.read(0, head, sizeof head) || std::memcmp(head, "CPK ", 4) != 0) return;
  Utf main;
  if (!main.read(file, 16, int64_t(le64(head + 8)))) return;
  const int64_t content = int64_t(main.number(0, "ContentOffset")), toc = int64_t(main.number(0, "TocOffset")), itoc = int64_t(main.number(0, "ItocOffset"));
  Utf table;
  if (toc > 0 && cpkTable(file, toc, table)) {
    const int64_t base = std::min(toc, content > 0 ? content : toc);
    for (uint32_t i = 0; i < table.count() && i < 500000; ++i) {
      const int64_t size = int64_t(table.number(i, "FileSize")), whole = int64_t(table.number(i, "ExtractSize"));
      if (size < 0x800 || (whole && whole != size)) continue;  // packed ones hold no sound
      const uint64_t from = table.number(i, "FileOffset");
      if (from > uint64_t(file.size())) continue;
      const int64_t at = base + int64_t(from);
      if (!liesIn(at, uint64_t(size), file.size())) continue;
      std::string name = table.text(i, "FileName");
      const std::string folder = table.text(i, "DirName");
      if (!folder.empty()) name = folder + "/" + name;
      if (extensionOf(name).empty()) name += sniff(file, at, size);
      inside.push_back({path + "/" + name, at, size});
    }
  }
  if (toc == 0 && itoc > 0) {
    // Only numbered: sizes in two lists (small and large files), the files one after the other in order of number.
    const int64_t align = std::clamp<int64_t>(int64_t(main.number(0, "Align")), 1, 1 << 24);
    Utf outer;
    if (!cpkTable(file, itoc, outer)) return;
    std::map<uint32_t, std::pair<int64_t, int64_t>> sizes;
    for (const char* list : {"DataL", "DataH"}) {
      Utf part;
      if (!outer.table(0, list, part)) continue;
      for (uint32_t i = 0; i < part.count() && i < 65536; ++i) sizes[uint32_t(part.number(i, "ID"))] = {int64_t(part.number(i, "FileSize")), int64_t(part.number(i, "ExtractSize"))};
    }
    int64_t at = content;
    for (const auto& [id, size] : sizes) {
      if (size.first < 0 || !liesIn(at, uint64_t(size.first), file.size())) break;
      const char* kind = size.first >= 0x800 && (size.second == 0 || size.second == size.first) ? sniff(file, at, size.first) : "";
      if (*kind) {
        char name[24];
        std::snprintf(name, sizeof name, "/%05u", id);
        inside.push_back({path + name + kind, at, size.first});
      }
      at += (size.first + align - 1) / align * align;
    }
  }
}

void addWwise(Source& file, const std::string& path, std::vector<Entry>& inside) {
  uint8_t head[28];
  if (!file.read(0, head, sizeof head) || std::memcmp(head, "AKPK", 4) != 0) return;
  const bool big = le32(head + 8) != 1;
  auto u32 = [big](const uint8_t* p) { return big ? be32(p) : le32(p); };
  const uint32_t languages = u32(head + 12), banks = u32(head + 16), sounds = u32(head + 20);
  std::vector<uint8_t> list;
  const int64_t start = 28 + int64_t(languages) - (u32(head + 4) + 8 >= 28 + languages + banks + sounds ? 0 : 4);
  for (const auto& [at, size] : {std::pair<int64_t, uint32_t>{start, banks}, {start + banks, sounds}}) {
    if (size < 4 || size > (64u << 20)) continue;
    list.resize(size);
    if (!file.read(at, list.data(), list.size())) return;
    const uint32_t count = u32(list.data());
    if (count == 0 || (size - 4) / count != 20) continue;
    for (uint32_t i = 0; i < count; ++i) {
      const uint8_t* e = list.data() + 4 + size_t(i) * 20;
      const int64_t unit = std::max<uint32_t>(1, u32(e + 4)), length = u32(e + 8), where = int64_t(u32(e + 12)) * unit;
      if (length < 0x800 || where + length > file.size()) continue;
      inside.push_back({path + "/" + std::to_string(u32(e)) + (at == start ? ".bnk" : ".wem"), where, length});
    }
  }
}

// LEGO games on the 3DS keep everything in one "FUSE" file, without names: sound lies in it unpacked, a song as two
// files of one channel, one after the other.
struct FusePair { int64_t first = 0, second = 0; };
void addFuse(Source& file, const std::string& path, std::vector<Entry>& inside, std::map<std::string, FusePair>& pairs) {
  uint8_t head[20];
  if (!file.read(0, head, sizeof head)) return;
  const uint32_t count = le32(head + 8), list = le32(head + 16);
  if (count == 0 || count > 200000 || int64_t(list) + int64_t(count) * 12 > file.size()) return;
  std::vector<uint8_t> table(size_t(count) * 12);
  if (!file.read(list, table.data(), table.size())) return;
  for (uint32_t i = 0; i < count; ++i) {
    const uint8_t* e = table.data() + size_t(i) * 12;
    const int64_t at = le32(e + 4), size = le32(e + 8) >> 5;
    uint8_t h[0x4C + 16];
    if ((le32(e + 8) & 15) == 13 || size < 0x1000 || at + size > file.size() || !file.read(at, h, sizeof h) || std::memcmp(h + 0x4C, "CWAV", 4) != 0) continue;
    const int64_t one = le32(h + 0x4C + 12);
    char name[40];
    std::snprintf(name, sizeof name, "/%08x%s.bcwav", le32(e), le32(h) == 0x600 ? "_stereo" : "");
    if (le32(h) == 0x600 && one > 0x100 && 0x4C + one * 2 <= size) {
      pairs[path + name] = {at + 0x4C, at + 0x4C + one};
      inside.push_back({path + name, at + 0x4C, one * 2});
    } else if (one > 0x100 && 0x4C + one <= size) {
      inside.push_back({path + name, at + 0x4C, one});
    }
  }
}
// Two CWAV files of one channel as one of two: the sound of each, with a header of its own.
class StereoWave : public Source {
public:
  StereoWave(std::shared_ptr<Source> file, FusePair pair) : file_(std::move(file)), pair_(pair) {
    uint8_t a[0xC0], b[0xC0];
    if (!file_ || !file_->read(pair.first, a, sizeof a) || !file_->read(pair.second, b, sizeof b)) return;
    // The place of a file's one channel: the numbers its decoder starts with, and its sound.
    auto channel = [](const uint8_t* h, uint32_t& coefs, uint32_t& sound) {
      const uint32_t info = le32(h + 0x18), data = le32(h + 0x24), list = info + 0x1C;
      if (info > 0x60 || le32(h + list) != 1) return false;
      const uint32_t entry = list + le32(h + list + 8);
      if (entry > 0xA0) return false;  // (list is 0x7C at most: list + 12 and entry + 16 lie within the 0xC0 bytes)
      coefs = entry + le32(h + entry + 12), sound = data + 8 + le32(h + entry + 4);
      return coefs <= 0xC0 - 0x2E;
    };
    uint32_t ca, sa, cb, sb;
    if (!channel(a, ca, sa) || !channel(b, cb, sb) || a[le32(a + 0x18) + 8] != 2) return;
    const uint32_t info = le32(a + 0x18);
    if (sa >= le32(a + 12) || sb >= le32(b + 12)) return;
    const int64_t bytes = std::min<int64_t>(le32(a + 12) - sa, le32(b + 12) - sb) & ~int64_t(31);
    if (bytes <= 0) return;
    at_ = {pair.first + sa, pair.second + sb}, each_ = bytes;
    head_.assign(0x140, 0);
    auto u32 = [&](size_t at, uint32_t v) { for (int i = 0; i < 4; ++i) head_[at + size_t(i)] = uint8_t(v >> (8 * i)); };
    std::memcpy(head_.data(), a, 0x40);
    size_ = int64_t(head_.size()) + bytes * 2;
    u32(0x0C, uint32_t(size_)), u32(0x18, 0x40), u32(0x1C, 0xE0), u32(0x24, 0x120), u32(0x28, uint32_t(bytes * 2 + 0x20));
    std::memcpy(head_.data() + 0x40, a + info, 0x1C);
    u32(0x44, 0xE0), u32(0x5C, 2);
    for (uint32_t c = 0; c < 2; ++c) {
      const uint32_t entry = 0x14 + c * 0x14, coefs = 0x3C + c * 0x30;  // (from the list, at 0x5C)
      u32(0x60 + c * 8, 0x7100), u32(0x64 + c * 8, entry);
      u32(0x5C + entry, 0x1F00), u32(0x60 + entry, 0x18 + uint32_t(bytes) * c), u32(0x64 + entry, 0x0300), u32(0x68 + entry, coefs - entry);
      std::memcpy(head_.data() + 0x5C + coefs, c ? b + cb : a + ca, 0x2E);
    }
    std::memcpy(head_.data() + 0x120, "DATA", 4), u32(0x124, uint32_t(bytes * 2 + 0x20));
  }
  bool ok() const { return size_ > 0; }
  int64_t size() const override { return size_; }
  bool read(int64_t at, void* to, size_t n) override {
    auto* out = static_cast<uint8_t*>(to);
    if (!liesIn(at, n, size_)) return false;
    while (n > 0) {
      const int64_t head = int64_t(head_.size());
      size_t part;
      if (at < head) {
        part = size_t(std::min<int64_t>(int64_t(n), head - at));
        std::memcpy(out, head_.data() + at, part);
      } else {
        const int64_t in = at - head, c = in / each_;
        part = size_t(std::min<int64_t>(int64_t(n), each_ - in % each_));
        if (!file_->read(at_[size_t(c)] + in % each_, out, part)) return false;
      }
      at += int64_t(part), out += part, n -= part;
    }
    return true;
  }

private:
  std::shared_ptr<Source> file_;
  FusePair pair_;
  std::vector<uint8_t> head_;
  std::array<int64_t, 2> at_{};
  int64_t each_ = 0, size_ = 0;
};

class Bytes : public Source {
public:
  explicit Bytes(std::vector<uint8_t> bytes) : bytes_(std::move(bytes)) {}
  int64_t size() const override { return int64_t(bytes_.size()); }
  bool read(int64_t at, void* to, size_t n) override {
    if (!liesIn(at, n, size())) return false;
    std::memcpy(to, bytes_.data() + at, n);
    return true;
  }

private:
  std::vector<uint8_t> bytes_;
};

// WayForward's volumes: packed as one piece, the list of files at the front. The same song lies in every volume that
// needs it: it is listed once.
void addVolume(Source& file, const std::string& path, std::vector<Entry>& inside, std::set<std::pair<std::string, int64_t>>& had) {
  uint8_t head[16];
  if (!file.read(0, head, sizeof head)) return;
  const int64_t packed = le32(head + 8), size = le32(head + 12);
  if (packed + 16 > file.size() || size < 0x1000) return;
  std::vector<uint8_t> first = inflated(file, 16, packed, size_t(std::min<int64_t>(size, 64 << 10)));
  if (first.size() < 0x40) return;
  // Two kinds of list: the older has its names at the very end, the newer right behind the list.
  const bool newer = le32(first.data() + 8) == 0x1C, wide = le32(first.data()) == 0x9EE6C000u;
  if ((!wide && le32(first.data()) != 0xB53D32CBu) || (!newer && le32(first.data() + 12) != 0x1C)) return;
  const uint32_t count = le32(first.data() + (newer ? 12 : 20)), list = le32(first.data() + (newer ? 16 : 24)), step = wide ? 24 : 20;
  if (count == 0 || count > 100000 || list > 0x1000) return;
  const int64_t names = newer ? int64_t(le32(first.data() + 20)) : size;
  if (names > size || list + int64_t(count) * step > names || size > (256 << 20)) return;
  if (names > int64_t(first.size())) first = inflated(file, 16, packed, size_t(names));
  if (int64_t(first.size()) < names) return;
  for (uint32_t i = 0; i < count; ++i) {
    const size_t entry = list + size_t(i) * step, name = (newer ? entry : 0) + size_t(le32(first.data() + entry + 4));
    const int64_t at = le32(first.data() + entry + 8), bytes = le32(first.data() + entry + step - 4);
    if (int64_t(name) >= names || bytes < (48 << 10) || at + bytes > size) continue;
    const std::string said(reinterpret_cast<const char*>(first.data() + name), strnlen(reinterpret_cast<const char*>(first.data() + name), std::min<size_t>(100, size_t(names) - name)));
    if (!hasSuffix(lowerCase(said), ".wave") || !had.emplace(said, bytes).second) continue;
    inside.push_back({path + "/" + said, at, bytes});
  }
}

class Archives : public Container {
public:
  explicit Archives(std::unique_ptr<Container> base) : base_(std::move(base)), files_(base_->files()) {}
  const char* format() const override { return base_->format(); }
  const std::vector<Entry>& files() const override { return files_; }
  std::shared_ptr<Source> image() override { return base_->image(); }
  std::shared_ptr<Source> open(const Entry& entry) override {
    Entry holder;
    if (entry.path == kWholeDisc) return base_->image();
    if (chipSongPath(entry.path)) {
      const Entry* parent = find(entry.path.substr(0, madeUp(entry.path)));
      const auto game = notes.find("path");
      return parent ? openChipSong(open(*parent), entry.path, game != notes.end() && game->second ? *static_cast<const std::string*>(game->second.get()) : "") : nullptr;
    }
    if (hasSuffix(entry.path, "/@film~sound.adx")) {
      const Entry* parent = find(entry.path.substr(0, madeUp(entry.path)));
      return parent ? openFilm(open(*parent)) : nullptr;
    }
    if (isBlocked(entry.path)) {
      const Entry* parent = find(entry.path.substr(0, madeUp(entry.path)));
      auto file = parent ? open(*parent) : nullptr;
      return file ? openBlocked(file, entry.offset, entry.size) : nullptr;
    }
    if (hasSuffix(entry.path, ".genh")) {
      // Plain sound described by its name.
      const size_t mark = madeUp(entry.path);
      RawSound sound;
      std::vector<RawSound> pieces;
      const std::string said = mark != std::string::npos ? entry.path.substr(mark + 2) : "";
      const Entry* parent = rawFrom(said, sound) || joinedFrom(said, pieces) ? find(entry.path.substr(0, mark)) : nullptr;
      if (parent) {
        auto file = open(*parent);
        std::shared_ptr<Source> right;
        if (sound.codec == 'y' || sound.codec == 't') if (const Entry* other = find(rightSide(parent->path))) right = open(*other);
        if (sound.codec == 'g' || sound.codec == 'j') return openParts(*this, parent->path, sound);
        return !file ? nullptr : pieces.empty() ? openRaw(file, sound, right) : openJoined(file, pieces);
      }
    }
    const auto zipped = zipped_.find(entry.path);
    if (zipped != zipped_.end()) {
      auto parent = open(zipped->second.first);
      return parent ? openZipEntry(parent, zipped->second.second, "") : nullptr;
    }
    {
      std::lock_guard lock(mutex_);
      const auto found = parents_.find(entry.path);
      if (found == parents_.end()) return hasSuffix(lowerCase(entry.path), ".mogg") ? openMogg(base_->open(entry)) : base_->open(entry);
      // (A Harmonix archive's stream files are always listed with their archive part, so .pss.vgs never gets here.)
      holder = found->second;
    }
    if (const auto volume = volumes_.find(holder.path); volume != volumes_.end()) {
      // (The last two stay unpacked: a song is opened several times while it is judged.)
      std::shared_ptr<Source> all;
      {
        std::lock_guard lock(mutex_);
        for (const auto& [path, source] : unpacked_) if (path == holder.path) all = source;
      }
      if (!all) {
        auto parent = open(holder);
        std::vector<uint8_t> bytes;
        if (parent && yaz0_.count(holder.path)) bytes = unYaz0(*parent, size_t(volume->second));
        else if (parent) bytes = inflated(*parent, 16, parent->size() - 16, size_t(volume->second));
        if (int64_t(bytes.size()) < volume->second) return nullptr;
        all = std::make_shared<Bytes>(std::move(bytes));
        std::lock_guard lock(mutex_);
        if (unpacked_.size() >= 2) unpacked_.erase(unpacked_.begin());
        unpacked_.emplace_back(holder.path, all);
      }
      return slice(all, entry.offset, entry.size);
    }
    auto parent = open(holder);
    if (const auto pair = pairs_.find(entry.path); parent && pair != pairs_.end()) {
      auto wave = std::make_shared<StereoWave>(parent, pair->second);
      return wave->ok() ? wave : nullptr;
    }
    if (parent && hasSuffix(lowerCase(entry.path), ".mogg")) return openMogg(slice(parent, entry.offset, entry.size));
    if (parent && hasSuffix(lowerCase(entry.path), ".pss.vgs")) return openPss(slice(parent, entry.offset, entry.size));
    return parent ? slice(parent, entry.offset, entry.size) : nullptr;
  }

  // Found by its place rather than a list: "DATA.BND/@000000670464-2225352.at3".
  const Entry* findFolded(const std::string& path) const override {
    if (path == kWholeDisc) {
      auto disc = base_->image();
      if (!disc) return nullptr;
      std::lock_guard lock(mutex_);
      return &made_.emplace(path, Entry{path, 0, disc->size()}).first->second;
    }
    const size_t mark = madeUp(path);
    if (mark == std::string::npos) {
      std::lock_guard lock(mutex_);
      if (indexed_ != files_.size()) {
        // (The list only grows: what is new is added. Made anew each time, a Harmonix archive of ten thousand files
        // took fifty million names.)
        if (indexed_ > files_.size()) index_.clear(), indexed_ = 0;
        index_.reserve(files_.size());
        for (size_t i = indexed_; i < files_.size(); ++i) {
          // (As Container::find writes a path.)
          std::string name = lowerCase(files_[i].path);
          std::replace(name.begin(), name.end(), '\\', '/');
          index_.try_emplace(name.substr(std::min(name.size(), name.find_first_not_of('/'))), i);
        }
        indexed_ = files_.size();
      }
      const auto found = index_.find(path);
      return found == index_.end() ? nullptr : &files_[found->second];
    }
    {
      std::lock_guard lock(mutex_);
      const auto made = made_.find(path);
      if (made != made_.end()) return &made->second;
    }
    const Entry* parent = find(path.substr(0, mark));
    long long at = 0, size = 0;
    if (parent && (chipSongPath(path) || path.compare(mark, 8, "/@score~") == 0 || hasSuffix(path, ".eapieces"))) {
      std::lock_guard lock(mutex_);
      return &made_.emplace(path, Entry{path, 0, parent->size}).first->second;
    }
    if (parent && path.compare(mark, 7, "/@film~") == 0) {
      const auto film = openFilm(const_cast<Archives*>(this)->open(*parent));
      if (!film) return nullptr;
      std::lock_guard lock(mutex_);
      return &made_.emplace(path, Entry{path, 0, film->size()}).first->second;
    }
    if (parent && path.compare(mark, 7, "/@join~") == 0) {
      std::vector<RawSound> pieces;
      if (!joinedFrom(path.substr(mark + 2), pieces)) return nullptr;
      for (const RawSound& p : pieces) if (p.offset + p.size > parent->size) return nullptr;
      std::lock_guard lock(mutex_);
      return &made_.emplace(path, Entry{path, 0, pieces.front().size}).first->second;
    }
    if (!parent || std::sscanf(path.c_str() + mark, "/@%lld-%lld", &at, &size) != 2 || at < 0 || size <= 0 || at + size > parent->size) return nullptr;
    if (hasSuffix(path, ".genh") || isBlocked(path)) {
      RawSound sound;
      if (!isBlocked(path) && !rawFrom(path.substr(mark + 2), sound)) return nullptr;
      std::lock_guard lock(mutex_);
      return &made_.emplace(path, Entry{path, int64_t(at), int64_t(size)}).first->second;
    }
    std::lock_guard lock(mutex_);
    parents_.emplace(path, *parent);
    return &made_.emplace(path, Entry{path, int64_t(at), int64_t(size)}).first->second;
  }

  // False when nothing new turned up.
  bool look(size_t from) {
    const size_t until = files_.size();
    for (size_t i = from; i < until; ++i) {
      const Entry entry = files_[i];
      const std::string kind = extensionOf(entry.path);
      // Harmonix's archives: a list (main_xbox.hdr, MAIN.HDR) of the files in its parts (_0.ark, _1.ark …).
      if (kind == "hdr" && entry.size >= 16 && entry.size <= (32 << 20)) {
        auto source = open(entry);
        std::vector<uint8_t> bytes(size_t(entry.size));
        std::vector<HarmonixFile> inside;
        if (!source || !source->read(0, bytes.data(), bytes.size()) || !harmonixArchive(bytes, entry.path, inside)) continue;
        const std::string folder = entry.path.substr(0, entry.path.rfind('/') + 1);
        for (HarmonixFile& f : inside) {
          const Entry* part = find(f.part);
          if (!part) part = find(folder + f.part.substr(f.part.rfind('/') + 1));
          if (!part || files_.size() > 1000000) continue;
          // A song in a video stream (Rock Band's PS2 songs) is listed as the VGS inside it.
          if (hasSuffix(lowerCase(f.path), ".pss")) f.path += ".vgs";
          if (parents_.emplace(f.path, *part).second) files_.push_back({f.path, f.offset, f.size});
        }
        continue;
      }
      if ((kind == "int" || kind == "eng") && entry.size > (1 << 20)) {
        const Entry* names = find(entry.path.substr(0, entry.path.size() - 7) + "DIR.AYB");
        std::vector<Entry> inside;
        if (auto lines = names ? open(*names) : nullptr) addVagWad(*lines, entry.size, entry.path, inside);
        for (Entry& e : inside) if (parents_.emplace(e.path, entry).second) files_.push_back(std::move(e));
        continue;
      }
      // The GameCube's disc-drive sound (DTK, as in .adp files) under another name: Smuggler's Run's music is .stm. It
      // has no head; every 32 bytes begin with two bytes said twice (a filter of 0-3 and a scale of 0-12 each).
      if ((kind == "stm" || kind == "str") && entry.size > 0x10000 && entry.size % 32 == 0) {
        uint8_t frames[32 * 16];
        auto source = files_.size() < 60000 ? open(entry) : nullptr;
        if (!source || !source->read(0x8000, frames, sizeof frames)) continue;
        bool dtk = true, sound = false;
        for (size_t f = 0; f < sizeof frames && dtk; f += 32) {
          const uint8_t* b = frames + f;
          dtk = b[0] == b[2] && b[1] == b[3] && (b[0] >> 4) <= 3 && (b[0] & 15) <= 12 && (b[1] >> 4) <= 3 && (b[1] & 15) <= 12;
          for (int i = 4; i < 32 && !sound; ++i) sound = b[i] != 0;
        }
        if (!dtk || !sound) continue;
        Entry inside{entry.path + ".adp", 0, entry.size};
        if (parents_.emplace(inside.path, entry).second) files_.push_back(std::move(inside));
        continue;
      }
      // Sound under another name than the one its kind has: 3DS games of Intelligent Systems and Camelot (four bytes of
      // their own first), of Bones and Team Ninja.
      if (kind == "bcstm" || kind == "hcamx" || kind == "ssw" || (kind == "wav" && entry.size > 0x1000)) {
        uint8_t begins[8];
        auto source = files_.size() < 60000 ? open(entry) : nullptr;
        if (!source || !source->read(0, begins, sizeof begins)) continue;
        const bool late = kind == "bcstm" && std::memcmp(begins + 4, "CSTM", 4) == 0;
        const char* real = late ? ".bcstm" : std::memcmp(begins, "HCA", 4) == 0 ? ".hca" : std::memcmp(begins, "XWSFILE", 8) == 0 ? ".xws" : std::memcmp(begins, "CWAV", 4) == 0 ? ".bcwav" : "";
        if (!*real) continue;
        std::string name = entry.path.substr(0, entry.path.rfind('.'));
        if (late) name = hasSuffix(name, ".dspadpcm") ? name.substr(0, name.size() - 9) : name + "_";
        Entry inside{name + real, late ? 4 : 0, entry.size - (late ? 4 : 0)};
        if (parents_.emplace(inside.path, entry).second) files_.push_back(std::move(inside));
        continue;
      }
      if (kind == "fib" || kind == "vol") {
        uint8_t begins[8];
        auto source = entry.size > 0x1000 ? open(entry) : nullptr;
        if (!source || !source->read(0, begins, sizeof begins)) continue;
        std::vector<Entry> inside;
        if (std::memcmp(begins, "FUSE1.", 6) == 0) addFuse(*source, entry.path, inside, pairs_);
        else if (le32(begins) == 0xD177F050u) {
          addVolume(*source, entry.path, inside, inVolumes_);
          uint8_t size[4];
          if (!inside.empty() && source->read(12, size, 4)) volumes_[entry.path] = le32(size);
        }
        for (Entry& e : inside) if (parents_.emplace(e.path, entry).second) files_.push_back(std::move(e));
        continue;
      }
      if ((kind == "szs" || kind == "arc" || kind == "carc" || kind == "rarc" || kind == "u8") && entry.size >= 0x40 && entry.size <= (64 << 20)) {
        // Nintendo's archives, packed (Yaz0) or not.
        auto source = open(entry);
        uint8_t head[4];
        if (!source || !source->read(0, head, 4)) continue;
        const bool packed = std::memcmp(head, "Yaz0", 4) == 0;
        if (!packed && std::memcmp(head, "RARC", 4) != 0 && be32(head) != 0x55AA382Du) continue;
        std::vector<uint8_t> bytes;
        if (packed) {
          bytes = unYaz0(*source, 64 << 20);
        } else {
          bytes.resize(size_t(entry.size));
          if (!source->read(0, bytes.data(), bytes.size())) continue;
        }
        std::vector<Entry> inside;
        addRarc(bytes, entry.path, inside);
        addU8(bytes, entry.path, inside);
        if (inside.empty() && packed && bytes.size() >= 16) {
          // One packed file, not an archive (Super Mario Galaxy): its sound set-up, or a song.
          const size_t slash = entry.path.rfind('/') + 1, dot = entry.path.rfind('.');
          const std::string stem = entry.path.substr(slash, dot > slash ? dot - slash : std::string::npos);
          const std::string low = lowerCase(entry.path);
          std::string kind;
          if (std::memcmp(bytes.data(), "AA_<", 4) == 0) kind = ".baa";
          else if (low.find("/seqs/") != std::string::npos || low.find("seq.arc/") != std::string::npos) kind = ".bms";
          else if (std::memcmp(bytes.data(), "RSTM", 4) == 0) kind = ".brstm";
          if (!kind.empty()) inside.push_back({entry.path + "/" + stem + kind, 0, int64_t(bytes.size())});
        }
        if (inside.empty()) continue;
        if (packed) {
          std::lock_guard lock(mutex_);
          volumes_[entry.path] = int64_t(bytes.size());
          yaz0_.insert(entry.path);
        }
        for (Entry& e : inside) {
          if (files_.size() > 1000000) break;
          if (parents_.emplace(e.path, entry).second) files_.push_back(std::move(e));
        }
        continue;
      }
      const bool named = kind == "afs" || kind == "cpk" || kind == "cvm" || kind == "pck" || kind == "zip" || kind == "big" || kind == "viv" || kind == "rcf" || kind == "gcp" || kind == "rev" || kind == "pod" || kind == "jbc" || kind == "mpq";
      if (!named && !(entry.size > (1 << 20) && (kind == "bin" || kind == "dat" || kind == "img" || kind == "pac" || kind == "pak" || kind == "pkb" || kind.empty()))) continue;  // (pkb: Xenoblade Chronicles, an "AFS")
      if (entry.size < 0x1000) continue;
      auto source = open(entry);
      uint8_t head[8];
      if (!source || !source->read(0, head, sizeof head)) continue;
      std::vector<Entry> inside;
      if (std::memcmp(head, "AFS\0", 4) == 0 || std::memcmp(head, "AFS ", 4) == 0) addAfs(*source, entry.path, inside);
      else if (std::memcmp(head, "CPK ", 4) == 0) addCpk(*source, entry.path, inside);
      else if (std::memcmp(head, "RADCORE ", 8) == 0) addRcf(*source, entry.path, inside);
      else if (kind == "gcp" || kind == "rev") addBlitz(*source, entry.path, inside);
      else if (kind == "jbc") addGcubs(*source, entry.path, inside);
      else if (std::memcmp(head, "MPQ\0", 4) == 0) addYukes(*source, entry.path, inside);
      else if (std::memcmp(head, "POD", 3) == 0 && head[3] && std::strchr("2345", head[3])) addPod3(*source, entry.path, inside);
      else if ((std::memcmp(head, "BIG", 3) == 0 && std::strchr("FH45", head[3])) || (named && head[0] == 0xC0 && head[1] == 0xFB)) addBig(*source, entry.path, inside);
      else if (std::memcmp(head, "DAVE", 4) == 0 || std::memcmp(head, "Hash", 4) == 0) addDave(*source, entry.path, inside);
      else if (const Entry* list = kind == "big" ? find(entry.path.substr(0, entry.path.size() - 3) + "FAT") : nullptr) {
        if (auto lines = open(*list)) addFat(*lines, entry.size, entry.path, inside);
      }
      else if (const Entry* names = kind == "dat" ? find(entry.path.substr(0, entry.path.size() - 3) + "FAT") : nullptr) {
        if (auto lines = open(*names)) addNamedFat(*lines, entry.size, entry.path, inside);
      }
      else if (std::memcmp(head, "AKPK", 4) == 0) addWwise(*source, entry.path, inside);
      else if (std::memcmp(head, "PK\x03\x04", 4) == 0) {
        std::vector<ZipEntry> entries;
        if (zipEntries(*source, entries)) {
          for (const ZipEntry& e : entries) {
            if (e.size < 0x800 || files_.size() > 1000000) continue;
            const std::string path = entry.path + "/" + e.name;
            if (zipped_.emplace(path, std::make_pair(entry, e)).second) files_.push_back({path, 0, e.size});
          }
        }
      }
      else if (std::memcmp(head, "CVMH", 4) == 0) {
        // A whole disc image in a file.
        if (auto disc = openIso9660(slice(source, 0x1800, source->size() - 0x1800))) {
          for (const Entry& e : disc->files()) inside.push_back({entry.path + "/" + e.path, 0x1800 + e.offset, e.size});
        }
      }
      for (Entry& e : inside) {
        if (files_.size() > 1000000) break;
        if (!parents_.emplace(e.path, entry).second) continue;
        files_.push_back(std::move(e));
      }
    }
    return files_.size() > until;
  }

private:
  std::unique_ptr<Container> base_;
  std::vector<Entry> files_;
  std::map<std::string, std::pair<Entry, ZipEntry>> zipped_;
  std::map<std::string, FusePair> pairs_;
  std::map<std::string, int64_t> volumes_;  // (how big each is when it is unpacked)
  std::set<std::string> yaz0_;  // (which of those are Nintendo's packing)
  std::set<std::pair<std::string, int64_t>> inVolumes_;
  std::vector<std::pair<std::string, std::shared_ptr<Source>>> unpacked_;
  mutable std::mutex mutex_;
  mutable std::unordered_map<std::string, size_t> index_;
  mutable size_t indexed_ = 0;
  mutable std::map<std::string, Entry> parents_, made_;
};

} // namespace

std::unique_ptr<Container> withArchives(std::unique_ptr<Container> base) {
  if (!base) return nullptr;
  const size_t before = base->files().size();
  auto all = std::make_unique<Archives>(std::move(base));
  if (all->look(0)) all->look(before);
  return all;
}

} // namespace gamemusic
