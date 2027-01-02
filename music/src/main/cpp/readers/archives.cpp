// Archives games keep their sound in: CRI's AFS, CPK and CVM, and Audiokinetic's packages. Only the lists are read;
// the sound files themselves lie in them unpacked.
#include "readers.h"
#include "amiga.h"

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
  // Sega's sequences without a name (the Dreamcast games of KID: Memories Off, Never 7, Ever 17) have their instruments in the
  // file before them: both get the sequence's number, as if they were called alike.
  std::map<uint32_t, std::string> songs;
  if (names.empty() && count < 2000) {
    uint32_t bank = 0;
    bool waits = false;
    for (uint32_t i = 0; i < count; ++i) {
      uint8_t mark[4];
      const int64_t at = le32(table.data() + i * 8), size = le32(table.data() + i * 8 + 4);
      if (at == 0 || size < 0x20 || at + size > file.size() || !file.read(at, mark, 4)) continue;
      if (!std::memcmp(mark, "SMPB", 4)) bank = i, waits = true;
      if (std::memcmp(mark, "SMSB", 4) || !waits) continue;
      char number[16];
      std::snprintf(number, sizeof number, "%05u", i);
      songs[i] = std::string(number) + ".msb", songs[bank] = std::string(number) + ".mpb", waits = false;
    }
  }
  std::map<std::string, int> uses;
  for (uint32_t i = 0; i < count; ++i) {
    const int64_t at = le32(table.data() + i * 8), size = le32(table.data() + i * 8 + 4);
    if (const auto song = songs.find(i); song != songs.end()) {
      inside.push_back({path + "/" + song->second, at, size});
      continue;
    }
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

// Its later kind, "ATG CORE CEMENT LIBRARY" (The Incredible Hulk: Ultimate Destruction, Crash Tag Team Racing): at 0x20 2, 1 when the numbers are high byte first;
// 0x24 and 0x28 the list's place and size, 0x2C and 0x30 the names', 0x34 0 when nothing is packed, 0x38 how many, then from 0x3C a hash, place and size for each.
// The songs are called by sums ("sound/rsd/0/00d96b50c8d51958.rsd"), but say themselves which file they were made of ("..\\..\\sounds\\music\\c1m2\\c1m2_main.wav").
void addLaterRcf(Source& file, const std::string& path, std::vector<Entry>& inside) {
  uint8_t head[0x3C];
  if (!file.read(0, head, sizeof head) || head[0x20] != 2 || head[0x21] != 1) return;
  const bool big = be32(head + 0x24) == 0x3C;  // (the GameCube's and the Wii's; low byte first on the PlayStation 2)
  const auto u32 = [big](const uint8_t* p) { return big ? be32(p) : le32(p); };
  if (u32(head + 0x34) != 0) return;
  const uint32_t at = u32(head + 0x24), count = u32(head + 0x38);
  if (at != 0x3C || !count || count > 200000) return;
  std::vector<uint8_t> table(size_t(count) * 12);
  if (!file.read(at, table.data(), table.size())) return;
  for (uint32_t i = 0; i < count; ++i) {
    const int64_t from = u32(&table[i * 12 + 4]), size = u32(&table[i * 12 + 8]);
    uint8_t h[0xA0];
    if (size < 0x8000 || from + size > file.size() || !file.read(from, h, sizeof h) || std::memcmp(h, "RSD", 3) != 0) continue;
    std::string name(reinterpret_cast<const char*>(h + 0x18), strnlen(reinterpret_cast<const char*>(h + 0x18), sizeof h - 0x18));
    std::replace(name.begin(), name.end(), '\\', '/');
    while (name.rfind("../", 0) == 0) name.erase(0, 3);
    // ("d:/depot/empire/game/export/sound/source/music/...")
    if (name.size() > 3 && name[1] == ':') {
      const size_t sound = lowerCase(name).find("/sound");
      name.erase(0, sound != std::string::npos ? sound + 1 : name.rfind('/') + 1);
    }
    if (const size_t dot = name.rfind('.'); dot != std::string::npos && name.size() - dot == 4) name.resize(dot);
    if (name.empty() || name.find(':') != std::string::npos || std::any_of(name.begin(), name.end(), [](char c) { return uint8_t(c) < 32 || uint8_t(c) > 126; })) {
      char number[16];
      std::snprintf(number, sizeof number, "%05u", i);
      name = number;
    }
    inside.push_back({path + "/" + name + ".rsd", from, size});
  }
}

// Radical's "RADCORE CEMENT LIBRARY" (.rcf: The Simpsons Hit & Run and Road Rage, Hulk, Dark Summit, Tetris Worlds, Crash
// Tag Team Racing): at 0x2C where the list is; the list is how many files, where their names are, how long they are,
// four bytes more, then for each a hash of its name, its place and size (sorted by the hash). The names (each its length, itself and four bytes more) come in
// the order the files lie in, so the n-th name is the n-th file by place. The list's numbers are in the console's
// order (high byte first on the GameCube), the names' always low byte first.
void addRcf(Source& file, const std::string& path, std::vector<Entry>& inside) {
  uint8_t head[0x30];
  if (!file.read(0, head, sizeof head)) return;
  if (!std::memcmp(head, "ATG CORE CEMENT LIBRARY", 23)) return addLaterRcf(file, path, inside);
  if (std::memcmp(head, "RADCORE CEMENT LIBRARY", 22) != 0) return;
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

// Another Japanese studio's (Yukigatari, Fragrance Tale): the files stand one behind another in an .ARC, each packed by itself (the
// more often a byte occurs, the fewer bits it has; the bits of every byte are used from the lowest up), and the .BIN of the same name
// lists them: "LSDARC V.100", how many, then for each whether it is packed, its place, both its sizes and its name.
struct Lsd {
  int64_t at = 0, packed = 0, size = 0;
  bool isPacked = false;
};
std::vector<uint8_t> unLsd(Source& file, const Lsd& member, size_t most) {
  if (!member.isPacked) {
    std::vector<uint8_t> out(std::min(most, size_t(member.size)));
    if (!file.read(member.at, out.data(), out.size())) out.clear();
    return out;
  }
  std::vector<uint8_t> b(size_t(std::min<int64_t>(member.packed, int64_t(most) * 4 + 1100)));
  if (b.size() < 300 || !file.read(member.at, b.data(), b.size()) || std::memcmp(b.data(), "LSD\x1ANH", 6)) return {};
  const size_t size = std::min<size_t>(most, le32(b.data() + 6));
  // (Two numbers for each step of the walk: the next step, or -1 - the byte.)
  std::vector<std::array<int, 2>> steps(1, {0, 0});
  size_t at = 14;
  for (int value = 0; value < 256; ++value) {
    if (at + 4 > b.size()) return {};
    const int bits = b[at++];
    if (!bits) continue;
    const int bytes = bits < 8 ? 1 : bits < 16 ? 2 : 3;
    if (bits > 23) return {};
    const uint32_t code = b[at] | (bytes > 1 ? uint32_t(b[at + 1]) << 8 : 0) | (bytes > 2 ? uint32_t(b[at + 2]) << 16 : 0);
    at += size_t(bytes);
    int step = 0;
    for (int i = 0; i < bits; ++i) {
      const int side = int(code >> i & 1);
      if (i + 1 == bits) {
        if (steps[size_t(step)][size_t(side)]) return {};
        steps[size_t(step)][size_t(side)] = -1 - value;
      } else {
        int next = steps[size_t(step)][size_t(side)];
        if (next < 0) return {};
        if (!next) next = int(steps.size()), steps.push_back({0, 0}), steps[size_t(step)][size_t(side)] = next;
        step = next;
      }
    }
  }
  std::vector<uint8_t> out;
  out.reserve(size);
  for (int step = 0; at < b.size() && out.size() < size; ++at) {
    for (int i = 0; i < 8 && out.size() < size; ++i) {
      const int next = steps[size_t(step)][size_t(b[at] >> i & 1)];
      if (!next) return out;
      if (next < 0) out.push_back(uint8_t(-1 - next)), step = 0;
      else step = next;
    }
  }
  return out;
}
// (Only recordings and scores are listed; voices, thousands of them, stay where they are.)
std::vector<std::pair<std::string, Lsd>> lsdMembers(Source& list, Source& file) {
  std::vector<std::pair<std::string, Lsd>> out;
  std::vector<uint8_t> b(size_t(std::min<int64_t>(list.size(), 1 << 16)));
  if (b.size() < 32 || !list.read(0, b.data(), b.size()) || std::memcmp(b.data(), "LSDARC V.100", 12)) return out;
  const uint32_t count = le32(b.data() + 12);
  if (!count || count > 600) return out;
  size_t at = 16;
  for (uint32_t i = 0; i < count && at + 17 < b.size(); ++i) {
    Lsd m;
    m.isPacked = le32(b.data() + at) != 0, m.at = le32(b.data() + at + 4), m.size = le32(b.data() + at + 8);
    m.packed = le32(b.data() + at + 12);
    const auto name = b.begin() + long(at) + 16, end = std::find(name, b.end(), 0);
    if (end == b.end() || !liesIn(m.at, size_t(m.isPacked ? m.packed : m.size), file.size()) || m.size > (64 << 20)) return {};
    const std::vector<uint8_t> begins = unLsd(file, m, 12);
    // (The list rounds some sizes up; a packed file says its own.)
    if (uint8_t own[10]; m.isPacked && file.read(m.at, own, sizeof own) && le32(own + 6) <= uint32_t(m.size)) m.size = le32(own + 6);
    const char* kind = begins.size() < 12 ? "" : !std::memcmp(begins.data(), "RIFF", 4) && !std::memcmp(begins.data() + 8, "WAVE", 4) ? ".wav" : !std::memcmp(begins.data(), "MThd", 4) ? ".mid" : "";
    if (*kind) out.emplace_back(std::string(name, end) + kind, m);
    at = size_t(end - b.begin()) + 1;
  }
  return out;
}

// The whole game in one image (Mercurius Pretty, Dreamcast): "PACK", then only the places of its files, the highest byte first.
// Its songs are Sega's sound bundles; what else lies there has no name either and stays where it is.
void addPackImage(Source& file, const std::string& path, std::vector<Entry>& inside) {
  uint8_t head[8];
  if (!file.read(0, head, sizeof head)) return;
  const int64_t first = be32(head + 4);
  if (first < 0x40 || first > (1 << 20) || (first & 3) || first > file.size()) return;
  std::vector<uint8_t> list(size_t(first) - 4);
  if (!file.read(4, list.data(), list.size())) return;
  std::vector<int64_t> places;
  for (size_t i = 0; i + 4 <= list.size(); i += 4) {
    const int64_t at = be32(list.data() + i);
    if (!at) continue;
    if (at > file.size() || (!places.empty() && at < places.back())) return;
    places.push_back(at);
  }
  places.push_back(file.size());
  for (size_t i = 0; i + 1 < places.size(); ++i) {
    const int64_t size = places[i + 1] - places[i];
    if (size < 0x8000 || !file.read(places[i], head, 4) || std::memcmp(head, "SMLT", 4)) continue;
    char name[32];
    std::snprintf(name, sizeof name, "/%05zu.mlt", i);
    inside.push_back({path + name, places[i], size});
  }
}

// Tenky's archives (.RQL, Hanagumi Taisen Columns 2 on the Dreamcast): how many sectors the head has, how many files there are, then
// for each its name, sector, length in sectors and date. Every sound file has 32 bytes of its own before it.
void addRql(Source& file, const std::string& path, std::vector<Entry>& inside) {
  uint8_t head[32];
  if (!file.read(0, head, sizeof head) || std::memcmp(head + 8, "Copyright by TENKY", 18)) return;
  const int64_t first = int64_t(le32(head)) * 2048;
  const uint32_t count = le32(head + 4);
  if (!count || count > 4096 || first < 32 + int64_t(count) * 32 || first > file.size()) return;
  std::vector<uint8_t> list(size_t(count) * 32);
  if (!file.read(32, list.data(), list.size())) return;
  for (uint32_t i = 0; i < count; ++i) {
    const uint8_t* e = &list[size_t(i) * 32];
    const std::string name(reinterpret_cast<const char*>(e), strnlen(reinterpret_cast<const char*>(e), 20)), low = lowerCase(name);
    const int64_t at = first + int64_t(le32(e + 20)) * 2048, size = int64_t(le32(e + 24)) * 2048;
    if ((!hasSuffix(low, ".msb") && !hasSuffix(low, ".mpb")) || size <= 32 || !liesIn(at, size_t(size), file.size())) continue;
    inside.push_back({path + "/" + name, at + 32, size - 32});
  }
}

// Kita e. White Illumination's cabinets (.CB, Dreamcast): "/CAB", "/FCB", "INFO" with twenty bytes a file (date, size, place,
// number), then ".STR" with their names. A file begins with "ENC0" when it is kept as it is.
void addCabinet(Source& file, const std::string& path, std::vector<Entry>& inside) {
  uint8_t head[28];
  if (!file.read(0, head, sizeof head) || std::memcmp(head, "/CAB", 4) || std::memcmp(head + 8, "/FCB", 4) || std::memcmp(head + 16, "INFO", 4)) return;
  const uint32_t count = le32(head + 24), length = le32(head + 20);
  if (!count || count > 5000 || length < 4 + count * 20) return;
  std::vector<uint8_t> list(size_t(length) + 8 + size_t(count) * 64);
  if (file.size() < 24 + int64_t(list.size()) || !file.read(24, list.data(), list.size()) || std::memcmp(&list[length], ".STR", 4)) return;
  auto name = list.begin() + long(length) + 12;
  for (uint32_t i = 0; i < count && name < list.end(); ++i) {
    const auto end = std::find(name, list.end(), 0);
    const std::string called(name, end);
    name = end + (end != list.end());
    const int64_t size = le32(&list[4 + size_t(i) * 20 + 8]), at = le32(&list[4 + size_t(i) * 20 + 12]);
    uint8_t h[12];
    if (size < 0x8000 || !liesIn(at, size_t(size) + 8, file.size()) || !hasSuffix(lowerCase(called), ".wav")) continue;
    if (file.read(at, h, sizeof h) && !std::memcmp(h, "ENC0", 4) && !std::memcmp(h + 8, "RIFF", 4)) inside.push_back({path + "/" + called, at + 8, size});
  }
}

// Izumo's ARCDIR.BIN (Dreamcast): how many folders at 4; for each 32 bytes: name, how many files, where their list is; there
// 32 bytes a file: name, size, place. What isn't used is filled with CC. Only the songs are listed.
void addArcDir(Source& file, const std::string& path, std::vector<Entry>& inside) {
  uint8_t head[32];
  if (!file.read(0, head, sizeof head) || le32(head + 12) != 0x800 || le32(head + 16) != 0xCCCCCCCCu || le32(head + 28) != 0xCCCCCCCCu) return;
  const uint32_t folders = le32(head + 4);
  if (!folders || folders > 100) return;
  const auto text = [](const uint8_t* e) { return std::string(reinterpret_cast<const char*>(e), strnlen(reinterpret_cast<const char*>(e), 24)); };
  std::vector<uint8_t> top(size_t(folders) * 32);
  if (!file.read(32, top.data(), top.size())) return;
  for (uint32_t f = 0; f < folders; ++f) {
    const uint32_t count = le32(&top[f * 32 + 24]), from = le32(&top[f * 32 + 28]);
    const std::string folder = text(&top[f * 32]);
    if (folder != "music") continue;
    std::vector<uint8_t> list(size_t(std::min<uint32_t>(count, 20000)) * 32);
    if (list.empty() || !file.read(from, list.data(), list.size())) continue;
    for (size_t e = 0; e < list.size(); e += 32) {
      const std::string name = text(&list[e]);
      const int64_t size = le32(&list[e + 24]), at = le32(&list[e + 28]);
      // (Its songs are called .wav and are the sound chip's own four bits a sample without any head.)
      if (size >= 0x8000 && liesIn(at, size_t(size), file.size()) && hasSuffix(lowerCase(name), ".wav")) inside.push_back({path + "/" + folder + "/" + name.substr(0, name.size() - 4), at, size});
    }
  }
}

// Pokemon XD's packs that hold a song: "FSYS", at 12 how many files, at 0x40 where their list is; each at 4 its place, at 8 its size, at 12 whether it is packed
// (0x80000000), at 0x1C where its name is. Songs are "x.ish" (the head) and "x.isd".
void addFsys(Source& file, const std::string& path, std::vector<Entry>& inside) {
  uint8_t head[0x44];
  if (!file.read(0, head, sizeof head) || std::memcmp(head, "FSYS", 4) != 0) return;
  const uint32_t count = be32(head + 12), list = be32(head + 0x40);
  if (!count || count > 64) return;
  for (uint32_t i = 0; i < count; ++i) {
    uint8_t at[4], e[0x28];
    char name[64] = {};
    if (!file.read(list + i * 4, at, 4) || !file.read(be32(at), e, sizeof e) || be32(e + 12) & 0x80000000u) continue;
    const int64_t named = be32(e + 0x1C), from = be32(e + 4), size = be32(e + 8);
    if (named + 1 >= file.size() || !file.read(named, name, size_t(std::min<int64_t>(sizeof name - 1, file.size() - named)))) continue;
    const std::string own = lowerCase(name);
    if ((hasSuffix(own, ".ish") || hasSuffix(own, ".isd")) && from + size <= file.size()) inside.push_back({path + "/" + name, from, size});
  }
}

// Whether the GameCube's disc-drive sound (DTK, ".adp") lies there: of every 32 bytes the third and fourth are the first and second again.
bool discSound(Source& file, int64_t at) {
  uint8_t f[0x400];
  if (!file.read(at, f, sizeof f)) return false;
  int sounding = 0;
  for (size_t i = 0; i < sizeof f; i += 32) {
    if (f[i] != f[i + 2] || f[i + 1] != f[i + 3] || (f[i] >> 4) > 3 || (f[i] & 15) > 12 || (f[i + 1] >> 4) > 3 || (f[i + 1] & 15) > 12) return false;
    sounding += f[i + 5] != 0 || f[i + 11] != 0 || f[i + 20] != 0;
  }
  return sounding > 4;
}

// Z-Axis's banks on the GameCube (Aggressive Inline, BMX XXX, Dave Mirra Freestyle BMX 2): "ZSND", "GCUB", how big, where the lists end, then for each list how many
// and where; the third list has for each song where it is and how big. (The later kind has one more number for each list and says "ADP " after each song.)
void addZsnd(Source& file, const std::string& path, std::vector<Entry>& inside) {
  uint8_t h[0x48];
  if (!file.read(0, h, sizeof h) || std::memcmp(h, "ZSNDGCUB", 8) != 0) return;
  bool first = true;
  for (int i = 0x14; i < 0x44; i += 8) first = first && be32(h + i) <= be32(h + i + 8 - (i == 0x3C ? 8 : 0));
  const uint32_t count = be32(h + (first ? 0x20 : 0x28)), list = be32(h + (first ? 0x24 : 0x30)), step = first ? 8 : 12;
  for (uint32_t i = 0; i < count && count < 5000; ++i) {
    uint8_t e[8];
    if (!file.read(list + int64_t(i) * step, e, sizeof e)) return;
    const int64_t from = be32(e), size = be32(e + 4);
    if (size > 0x20000 && from + size <= file.size() && discSound(file, from + size / 64 * 32)) inside.push_back({path + "/Song " + std::to_string(i + 1) + ".adp", from, size});
  }
}

// Capcom's packs of ordinary Ogg files (Mega Man X Collection): "PACK", 1, how many, then for each where, how long, and a number; low byte first.
void addOggPack(Source& file, const std::string& path, std::vector<Entry>& inside) {
  uint8_t head[12];
  if (!file.read(0, head, sizeof head) || std::memcmp(head, "PACK", 4) != 0 || le32(head + 4) != 1) return;
  const uint32_t count = le32(head + 8);
  if (!count || count > 4000) return;
  std::vector<uint8_t> list(size_t(count) * 12);
  if (!file.read(12, list.data(), list.size())) return;
  for (uint32_t i = 0; i < count; ++i) {
    const int64_t from = le32(&list[i * 12]), size = le32(&list[i * 12 + 4]);
    uint8_t sign[4];
    if (size > 0x1000 && from + size <= file.size() && file.read(from, sign, 4) && std::memcmp(sign, "OggS", 4) == 0) inside.push_back({path + "/Song " + std::to_string(i + 1) + ".ogg", from, size});
  }
}

// Acclaim Austin's "supertree" (Turok: Evolution): how many, then 16 bytes each: where, how big, the name as a check number (in order), a sum. All sounds are in a tree
// of their own inside it; the long ones with Acclaim's stream head are its music.
void addTree(Source& file, const std::string& path, int64_t base, int64_t size, int depth, std::vector<Entry>& inside) {
  uint8_t h[4];
  if (!file.read(base, h, 4)) return;
  const int64_t count = be32(h);
  if (count < 2 || count > 100000 || 4 + count * 16 > size) return;
  std::vector<uint8_t> list(size_t(count) * 16);
  if (!file.read(base + 4, list.data(), list.size())) return;
  std::vector<std::pair<int64_t, int64_t>> places;
  for (int64_t i = 0; i < count; ++i) {
    const uint8_t* e = &list[size_t(i) * 16];
    const int64_t from = be32(e), bytes = be32(e + 4);
    if (from + bytes > size || (i && be32(e + 8) < be32(e - 8))) return;
    if (bytes >= 0x8000) places.push_back({from, bytes});
  }
  std::sort(places.begin(), places.end());
  for (const auto& [from, bytes] : places) {
    if (!file.read(base + from, h, 4)) return;
    if (!depth && bytes > (16 << 20)) addTree(file, path, base + from, bytes, 1, inside);
    if (!std::memcmp(h, "AAAp", 4)) inside.push_back({path + "/music/Song " + std::to_string(inside.size() + 1) + ".dsp", base + from, bytes});
  }
}

// Inevitable's archives (The Hobbit): "x.dfs" lists what is in "x.000": "SFDX", at 16 how many, at 32 where the list is, at 36 where the names are; 24 bytes each: two
// parts of the name, folder, ending, place, size; low byte first. The songs are in packages of their own, "MUSIC_*.AUDIOPKG": "v1.5", at 0xA0 how many names (from
// 0xEC on), at 0xC4 how many samples (two for each song, its sides), whose list has 40 bytes each: place, size, ..., at 16 the kind (2: MP3), samples, rate.
void addDfs(Source& file, const std::string& path, Source& list, std::vector<Entry>& inside) {
  std::vector<uint8_t> d(size_t(std::min<int64_t>(list.size(), 4 << 20)));
  if (d.size() < 64 || !list.read(0, d.data(), d.size()) || std::memcmp(d.data(), "SFDX", 4) != 0) return;
  const size_t count = le32(&d[16]), at = le32(&d[32]), names = le32(&d[36]);
  auto text = [&](size_t i) { std::string s; for (size_t p = names + i; p < d.size() && d[p]; ++p) s += char(d[p]); return s; };
  for (size_t i = 0; i < count && at + (i + 1) * 24 <= d.size(); ++i) {
    const uint8_t* e = &d[at + i * 24];
    const std::string stem = text(le32(e)) + text(le32(e + 4));
    const int64_t from = le32(e + 16), size = le32(e + 20);
    if (lowerCase(stem).rfind("music_", 0) != 0 || lowerCase(text(le32(e + 12))) != ".audiopkg" || size < 0x1000 || from + size > file.size()) continue;
    std::vector<uint8_t> p(size_t(std::min<int64_t>(size, 0x10000)));
    if (!file.read(from, p.data(), p.size()) || std::memcmp(p.data(), "v1.5", 4) != 0) continue;
    const size_t called = be32(&p[0xA0]), samples = be32(&p[0xC4]);
    std::vector<std::string> own;
    size_t o = 0xEC;
    for (size_t k = 0; k < called && k < 500 && o < p.size(); ++k, ++o) {
      std::string s;
      for (; o < p.size() && p[o]; ++o) s += char(p[o]);
      own.push_back(s);
    }
    auto rate = [&](size_t q) { return q + 40 <= p.size() && be32(&p[q + 16]) == 2 && be32(&p[q + 24]) >= 8000 && be32(&p[q + 24]) <= 48000; };
    for (o &= ~size_t(1); o + 80 < p.size() && !(rate(o) && rate(o + 40) && be32(&p[o]) % 0x800 == 0 && be32(&p[o]) && be32(&p[o]) == be32(&p[o + 40])); o += 2) {}
    for (size_t k = 0; k + 1 < samples && rate(o + k * 40); k += 2) {
      const int64_t there = be32(&p[o + k * 40]), bytes = be32(&p[o + k * 40 + 4]);
      std::vector<uint8_t> first(0x800);
      if (there + bytes > size || bytes < 0x1000 || !file.read(from + there, first.data(), first.size())) break;
      size_t skip = 0;
      while (skip + 1 < first.size() && !(first[skip] == 0xFF && (first[skip + 1] & 0xFE) == 0xFA)) ++skip;
      if (skip + 1 >= first.size()) continue;
      inside.push_back({path + "/" + (own.size() * 2 == samples ? own[k / 2] : stem + (samples > 2 ? " " + std::to_string(k / 2 + 1) : "")) + ".mp3", from + there + int64_t(skip), bytes - int64_t(skip)});
    }
  }
}

// Need for Speed: Underground (GameCube): whole songs one behind the other in one file, each a stream of its own. (Files of speech have hundreds.)
void addAst(Source& file, const std::string& path, std::vector<Entry>& inside) {
  uint8_t head[4];
  if (file.size() < (4 << 20) || !file.read(0, head, 4) || std::memcmp(head, "SCHl", 4) != 0) return;
  EaWalk walk;
  eaWalk(file, 0, file.size(), walk, 201);
  if (walk.pieces.size() < 2 || walk.pieces.size() > 200) return;
  char name[16];
  for (size_t i = 0; i < walk.pieces.size(); ++i) {
    std::snprintf(name, sizeof name, "/%03zu.asf", i + 1);
    inside.push_back({path + name, walk.pieces[i].offset, walk.pieces[i].size});
  }
}

// "MPAK" (Terminator 3: The Redemption): at 8 how many files, from 16 for each its place, size and name (from 16); low byte first.
void addMpak(Source& file, const std::string& path, std::vector<Entry>& inside) {
  uint8_t head[16];
  if (!file.read(0, head, sizeof head) || std::memcmp(head, "MPAK", 4) != 0) return;
  const uint32_t count = le32(head + 8);
  if (!count || count > 20000) return;
  std::vector<uint8_t> list(size_t(count) * 12);
  if (!file.read(16, list.data(), list.size())) return;
  for (uint32_t i = 0; i < count; ++i) {
    const int64_t from = le32(&list[i * 12]), size = le32(&list[i * 12 + 4]), named = 16 + int64_t(le32(&list[i * 12 + 8]));
    char name[80] = {};
    if (from + size > file.size() || named + 1 >= file.size() || !file.read(named, name, size_t(std::min<int64_t>(sizeof name - 1, file.size() - named)))) continue;
    if (hasSuffix(lowerCase(name), ".mds")) inside.push_back({path + "/" + name, from, size});
  }
}

// Krome's archives (Ty the Tasmanian Tiger 2, The Legend of Spyro: A New Beginning): "RKV2", how many files, how long their names are, ..., where the list is;
// 20 bytes each: name, 0, size, place, sum. Only the songs are listed (".mus": the GameCube's and Wii's begin with their size, the
// PlayStation 2's with "MUSC", which vgmstream knows).
// The first ones (Ty the Tasmanian Tiger, Jimmy Neutron: Jet Fusion) have no mark; their list stands at the end: 64 bytes a file (name, its folder,
// size, 0, place, ...), 256 a folder, and last how many there are of both.
void addRkv(Source& file, const std::string& path, std::vector<Entry>& inside) {
  uint8_t head[32];
  if (!file.read(0, head, sizeof head)) return;
  if (std::memcmp(head, "RKV2", 4) != 0) {
    if (!file.read(file.size() - 8, head, 8)) return;
    const uint32_t count = le32(head), folders = le32(head + 4);
    const int64_t at = file.size() - 8 - int64_t(folders) * 256 - int64_t(count) * 64;
    if (!count || count > 100000 || !folders || folders > 5000 || at <= 0) return;
    std::vector<uint8_t> list(size_t(file.size() - 8 - at));
    if (!file.read(at, list.data(), list.size())) return;
    for (uint32_t i = 0; i < count; ++i) {
      const uint8_t* e = &list[size_t(i) * 64];
      const std::string name(reinterpret_cast<const char*>(e), strnlen(reinterpret_cast<const char*>(e), 32));
      const int64_t size = le32(e + 36), from = le32(e + 44);
      uint8_t h[12];
      if (size < 0x10000 || !hasSuffix(lowerCase(name), ".mus") || le32(e + 32) >= folders || from + size > at || !file.read(from, h, sizeof h)) continue;
      if (std::memcmp(h, "MUSC", 4) != 0 && (be32(h + 4) != 0x8000 || be32(h + 8) != 0x80)) continue;
      const char* f = reinterpret_cast<const char*>(&list[size_t(count) * 64 + le32(e + 32) * 256]);
      std::string folder(f, strnlen(f, 256));
      std::replace(folder.begin(), folder.end(), '\\', '/');
      inside.push_back({path + "/" + folder + name, from, size});
    }
    return;
  }
  const uint32_t count = le32(head + 4), letters = le32(head + 8);
  const int64_t at = le32(head + 20);
  if (!count || count > 100000 || letters > (4 << 20) || at + int64_t(count) * 20 + letters > file.size()) return;
  std::vector<uint8_t> list(size_t(count) * 20 + letters + 1);
  if (!file.read(at, list.data(), list.size() - 1)) return;
  for (uint32_t i = 0; i < count; ++i) {
    const uint8_t* e = &list[i * 20];
    if (le32(e) >= letters) continue;
    const std::string name = reinterpret_cast<const char*>(&list[count * 20 + le32(e)]);
    const int64_t size = le32(e + 8), from = le32(e + 12);
    uint8_t h[12];
    if (size < 0x10000 || !hasSuffix(lowerCase(name), ".mus") || from + size > file.size() || !file.read(from, h, sizeof h)) continue;
    if (std::memcmp(h, "MUSC", 4) != 0 && (be32(h + 4) != 0x8000 || be32(h + 8) != 0x80)) continue;
    inside.push_back({path + "/" + name, from, size});
  }
}

// Namco's songs one after the other ("Cstr", R-Racing Evolution), each at a sector's beginning. Both sides' heads are at 0x20 and 0x80.
void addCstr(Source& file, const std::string& path, std::vector<Entry>& inside) {
  int number = 0;
  for (int64_t at = 0; at + 0x800 < file.size() && number < 5000;) {
    uint8_t h[0x30];
    if (!file.read(at, h, sizeof h) || std::memcmp(h, "Cstr", 4) != 0) return;
    ++number;
    int64_t size = (0x100 + int64_t(be32(h + 0x24)) + 0x7FF) & ~int64_t(0x7FF);
    // (There is sometimes one sector more; a song in one channel is half as long.)
    uint8_t sign[4];
    int64_t next = at + 0x800;
    for (const int64_t to : {at + size, at + size + 0x800, at + size + 0x1000, at + size + 0x1800}) if (to == file.size() || (file.read(to, sign, 4) && !std::memcmp(sign, "Cstr", 4))) { next = to; break; }
    while (next < file.size() && (!file.read(next, sign, 4) || std::memcmp(sign, "Cstr", 4) != 0)) next += 0x800;
    char name[24];
    std::snprintf(name, sizeof name, "%03d.dsp", number);
    if (next - at > (200 << 10)) inside.push_back({path + "/" + name, at, std::min(next, file.size()) - at});
    at = next;
  }
}

// Eurocom's archives (Sphinx and the Cursed Mummy, Buffy, Batman Begins, Spyro: A Hero's Tail; GoldenEye 007, Dead Space: Extraction and others on the Wii): all
// files in "Filelist.000", what they are in "Filelist.bin": 7 (or 5, 6), its size, how many, 0x10000, where the names begin (from 0x10); then for each file size,
// number, version, flags, how many places and the places (offset, which volume). The names are made unreadable: character k of name i is 0xEA + i + k more than it
// was. (On the PlayStation 2 and the Xbox these numbers are the other way round.) Before that a "Filelist.txt" says them, with the numbers. Songs are ".sfx" files ("MUSX"). Only they are listed.
void addFilelist(Source& file, const std::string& path, Source& list, Source* text, std::vector<Entry>& inside) {
  if (list.size() < 0x40 || list.size() > (16 << 20)) return;
  std::vector<uint8_t> b(static_cast<size_t>(list.size()));
  if (!list.read(0, b.data(), b.size())) return;
  const bool big = b[0] == 0;
  const auto number = [big](const uint8_t* p) { return big ? be32(p) : le32(p); };
  const uint32_t version = number(&b[0]);
  if (version < 5 || version > 7) return;
  const uint32_t count = number(&b[8]), volume = uint32_t(std::atoi(path.c_str() + path.size() - 3));
  if (!count || count > 100000) return;
  struct File { std::string name; uint32_t number, size; int64_t at; };
  std::vector<File> all;
  size_t o = 0x14;
  const size_t names = 0x10 + size_t(number(&b[16]));
  for (uint32_t i = 0; i < count && o + 20 <= b.size(); ++i) {
    File f{{}, number(&b[o + 4]), number(&b[o]), -1};
    const uint32_t places = number(&b[o + 16]);
    o += 20;
    for (uint32_t k = 0; k < places && o + 8 <= b.size(); ++k, o += 8) if (f.at < 0 && number(&b[o + 4]) == volume) f.at = number(&b[o]);
    if (version >= 6 && names + i * 4 + 4 <= b.size()) {
      for (size_t p = names + i * 4 + number(&b[names + i * 4]), k = 0; p + k < b.size() && k < 300; ++k) {
        const char c = char(uint8_t(b[p + k] - 0xEA - i - k));
        if (!c) break;
        f.name += c;
      }
    }
    all.push_back(std::move(f));
  }
  if (text && text->size() < (16 << 20)) {
    std::string t(static_cast<size_t>(text->size()), 0);
    std::map<uint32_t, std::string> said;
    if (text->read(0, t.data(), t.size())) {
      for (size_t line = 0; line < t.size();) {
        const size_t end = std::min(t.find('\n', line), t.size()), len = t.find(" : Len", line), hash = t.find("Hash 0x", line);
        if (len < end && hash < end) {
          size_t stop = len;
          while (stop > line && t[stop - 1] == ' ') --stop;
          said[uint32_t(std::strtoul(t.c_str() + hash + 7, nullptr, 16))] = t.substr(line, stop - line);
        }
        line = end + 1;
      }
    }
    for (File& f : all) if (const auto n = said.find(f.number); n != said.end() && f.name.empty()) f.name = n->second;
  }
  // (Sphinx: what its songs are called, "#define MFX_Aby_Main 0x1BE00003" for "hce00003.sfx".)
  std::map<uint32_t, std::string> called;
  for (const File& f : all) {
    if (f.at < 0 || f.size > (1 << 20) || !hasSuffix(lowerCase(f.name), "mfx_defines.h")) continue;
    std::string t(f.size, 0);
    if (!file.read(f.at, t.data(), t.size())) continue;
    for (size_t at = t.find("#define MFX_"); at != std::string::npos; at = t.find("#define MFX_", at + 1)) {
      const size_t from = at + 12, end = t.find_first_of(" \t", from), number = t.find("0x", from);
      if (end != std::string::npos && number != std::string::npos && number < from + 120) called[uint32_t(std::strtoul(t.c_str() + number + 2, nullptr, 16)) & 0xFFFF] = t.substr(from, end - from);
    }
  }
  const auto song = [](const std::string& name) { return name.find("\\music\\") != std::string::npos || name.find("_mus_") != std::string::npos; };
  const bool some = std::any_of(all.begin(), all.end(), [&](const File& f) { return f.at >= 0 && song(lowerCase(f.name)) && hasSuffix(lowerCase(f.name), ".sfx"); });
  for (const File& f : all) {
    const std::string lower = lowerCase(f.name);
    if (f.at < 0 || f.size < 0x8000 || !liesIn(f.at, f.size, file.size()) || (!lower.empty() && !hasSuffix(lower, ".sfx"))) continue;
    if (some ? !song(lower) : f.size < (400 << 10) || lower.find("streamdata") != std::string::npos || lower.find("ffff.sfx") != std::string::npos) continue;
    uint8_t magic[4];
    if (!file.read(f.at, magic, sizeof magic) || std::memcmp(magic, "MUSX", 4) != 0) continue;
    std::string name = f.name.substr(f.name.find_last_of('\\') + 1);
    for (const char* lead : {"_mus_", "mfx_", "mus_"}) if (lowerCase(name).rfind(lead, 0) == 0) name = name.substr(std::strlen(lead));
    if (lower.size() > 12 && lower.compare(lower.size() - 12, 4, "hce0") == 0) {
      if (const auto n = called.find(uint32_t(std::strtoul(lower.c_str() + lower.size() - 8, nullptr, 16))); n != called.end()) name = n->second + ".sfx";
    }
    if (name.empty()) {
      char number[24];
      std::snprintf(number, sizeof number, "%08x.sfx", f.number);
      name = number;
    }
    inside.push_back({path + (some ? "/music/" : "/") + name, f.at, f.size});
  }
}

// The archives of the same Japanese adventures ("SARC"): the list of files is packed, the files lie behind it, each at a sector's
// beginning. Their voices, thousands of them, stay where they are.
void addSarc(Source& file, const std::string& path, std::vector<Entry>& inside) {
  uint8_t head[32];
  if (!file.read(0, head, sizeof head) || head[4] != 1 || head[5]) return;
  const uint32_t count = head[6] | head[7] << 8, packed = le32(head + 8), size = le32(head + 12);
  if (!count || count > 600 || packed > (1 << 20) || size > (1 << 20) || size < count * 12) return;
  std::vector<uint8_t> in(packed), list;
  if (!file.read(32, in.data(), in.size())) return;
  std::vector<uint8_t> ring(4096);
  size_t to = 0xFEE, i = 0;
  const auto put = [&](uint8_t c) { list.push_back(c), ring[to] = c, to = (to + 1) & 0xFFF; };
  while (list.size() < size && i < in.size()) {
    const uint8_t flags = in[i++];
    for (int k = 0; k < 8 && list.size() < size && i < in.size(); ++k) {
      if (flags >> k & 1) { put(in[i++]); continue; }
      if (i + 1 >= in.size()) return;
      const size_t from = in[i] | (in[i + 1] & 0xF0) << 4, n = (in[i + 1] & 15) + 3;
      i += 2;
      for (size_t q = 0; q < n && list.size() < size; ++q) put(ring[(from + q) & 0xFFF]);
    }
  }
  if (list.size() < size) return;
  const int64_t data = (32 + int64_t(packed) + 2047) & ~int64_t(2047);
  for (uint32_t n = 0; n < count; ++n) {
    const uint8_t* e = list.data() + n * 12;
    const uint32_t name = le32(e), at = le32(e + 4), bytes = le32(e + 8);
    if (at >> 24 || name >= size || name + 1 + list[name] > size || !bytes) continue;  // (a folder)
    const std::string said(reinterpret_cast<const char*>(list.data() + name + 1), strnlen(reinterpret_cast<const char*>(list.data() + name + 1), list[name]));
    if (data + int64_t(at) * 2048 + bytes > file.size()) continue;
    inside.push_back({path + "/" + said, data + int64_t(at) * 2048, int64_t(bytes)});
  }
}

// The songs of some Japanese adventures on the Dreamcast (Kimi ga Nozomu Eien, Princess Holiday: BGM.ARC) are Ogg Vorbis whose
// first page says "sneo" where the format's version (nothing) belongs; in the newer ones it also lacks the bit rates and the
// sizes of the blocks, which are the usual ones. What a decoder has to know about the tables is missing as well: only their name
// stands there ("S3", or one name for each table), and the game's program holds them, made ready for its own decoder. They are
// brought back into the form every player knows, and the song gets them in front.
uint32_t oggSum(const uint8_t* p, size_t n) {
  uint32_t c = 0;
  for (size_t i = 0; i < n; ++i) {
    c ^= uint32_t(p[i]) << 24;
    for (int k = 0; k < 8; ++k) c = c & 0x80000000u ? c << 1 ^ 0x04C11DB7u : c << 1;
  }
  return c;
}
class VorbisBits {
public:
  std::vector<uint8_t> out{5, 'v', 'o', 'r', 'b', 'i', 's'};
  void put(uint32_t value, int bits) {
    for (int i = 0; i < bits; ++i, ++at_) {
      if (!(at_ & 7)) out.push_back(0);
      out.back() |= uint8_t((value >> i & 1) << (at_ & 7));
    }
  }
  static int bitsOf(uint32_t v) {
    int n = 0;
    for (; v; v >>= 1) ++n;
    return n;
  }
  // A table: how long each entry's code is, and the values it stands for (in parts of 2 to the power of `parts`).
  void book(int dimensions, const std::vector<uint8_t>& lengths, const std::vector<int>& values, int parts = 0) {
    put(0x564342, 24), put(uint32_t(dimensions), 16), put(uint32_t(lengths.size()), 24), put(0, 1);
    const bool gaps = std::find(lengths.begin(), lengths.end(), 0) != lengths.end();
    put(gaps, 1);
    for (const uint8_t l : lengths) {
      if (gaps) put(l != 0, 1);
      if (l) put(l - 1u, 5);
    }
    put(values.empty() ? 0 : 1, 4);
    if (values.empty()) return;
    const int least = *std::min_element(values.begin(), values.end()), most = *std::max_element(values.begin(), values.end());
    const int bits = std::max(1, bitsOf(uint32_t(most - least)));
    number(least, parts), number(1, parts), put(uint32_t(bits - 1), 4), put(0, 1);
    for (const int v : values) put(uint32_t(v - least), bits);
  }

private:
  size_t at_ = 0;
  void number(int v, int parts) {  // (21 bits of a number and the power of two it is multiplied with)
    uint32_t m = uint32_t(v < 0 ? -v : v);
    int power = 788 - parts;
    for (; m && m < 0x100000; m <<= 1) --power;
    put(m | uint32_t(m ? power : 0) << 21 | (v < 0 ? 0x80000000u : 0), 32);
  }
};
// The values an entry stands for are all made of the same few numbers, one for each place of the entry's number written with
// as many digits as it has values.
std::vector<int> fewValues(int dimensions, uint32_t entries, const std::vector<std::pair<uint32_t, const int16_t*>>& used) {
  uint32_t base = 1;
  const auto power = [&](uint32_t b) {
    uint64_t n = 1;
    for (int d = 0; d < dimensions; ++d) n *= b;
    return n;
  };
  while (power(base + 1) <= entries) ++base;
  std::vector<int> out(base);
  for (const auto& [entry, values] : used) {
    uint32_t rest = entry;
    for (int d = 0; d < dimensions; ++d, rest /= base) out[rest % base] = values[d];
  }
  return out;
}
std::vector<uint8_t> tablesNamed(const std::vector<uint8_t>& program, const char name[3]) {
  constexpr uint32_t kAt = 0x8C010000;
  const size_t size = program.size() & ~size_t(3);
  const auto word = [&](size_t at) { return at + 4 <= size ? le32(program.data() + at) : 0; };
  const auto place = [&](uint32_t pointer, size_t bytes) -> size_t { return pointer >= kAt && !(pointer & 1) && uint64_t(pointer - kAt) + bytes <= size ? pointer - kAt : 0; };
  for (size_t at = 0; at + 200 <= size; at += 4) {
    const size_t said = place(word(at), 3);
    if (!said || std::memcmp(program.data() + said, name, 3)) continue;
    std::vector<size_t> parts;
    for (size_t k = at + 4; parts.size() < 264; k += 4) {
      const size_t part = place(word(k), 40);
      if (!part) break;
      parts.push_back(part);
    }
    // (Two kinds of block, two maps, two floors, two residues, the tables.)
    if (parts.size() < 9) continue;
    VorbisBits b;
    b.put(uint32_t(parts.size() - 9), 8);
    bool good = true;
    for (size_t k = 8; k < parts.size() && good; ++k) {
      const size_t e = parts[k];
      const uint32_t dimensions = word(e), entries = word(e + 4), used = word(e + 8);
      const size_t values = place(word(e + 12), size_t(used) * dimensions * 2), index = place(word(e + 20), size_t(used) * 2), lengths = place(word(e + 24), size_t(used) * 2);
      if (!dimensions || dimensions > 16 || !entries || entries > 0x10000 || !used || used > entries || !index || !lengths) { good = false; break; }
      std::vector<uint8_t> l(entries);
      std::vector<std::vector<int16_t>> kept(used);
      std::vector<std::pair<uint32_t, const int16_t*>> v;
      for (uint32_t i = 0; i < used; ++i) {
        const uint32_t entry = le16(program.data() + index + 2 * i), n = le16(program.data() + lengths + 2 * i);
        if (entry >= entries || !n || n > 32) { good = false; break; }
        l[entry] = uint8_t(n);
        if (values) {
          for (uint32_t d = 0; d < dimensions; ++d) kept[i].push_back(int16_t(le16(program.data() + values + 2 * (i * dimensions + d))));
          v.emplace_back(entry, kept[i].data());
        }
      }
      if (good) b.book(int(dimensions), l, v.empty() ? std::vector<int>{} : fewValues(int(dimensions), entries, v));
    }
    if (!good) continue;
    b.put(0, 6), b.put(0, 16);
    b.put(1, 6);
    for (size_t k = 4; k < 6; ++k) {
      const size_t f = parts[k];
      const auto of = [&](size_t i) { return word(f + 4 * i); };
      b.put(1, 16), b.put(of(0), 5);
      uint32_t most = 0, posts = 0;
      if (of(0) > 31) return {};
      for (uint32_t i = 0; i < of(0); ++i) b.put(of(1 + i), 4), most = std::max(most, of(1 + i) & 15), posts += of(32 + (of(1 + i) & 15));
      for (uint32_t c = 0; c <= most; ++c) {
        b.put(of(32 + c) - 1, 3), b.put(of(48 + c), 2);
        if (of(48 + c)) b.put(of(64 + c), 8);
        for (uint32_t i = 0; i < 1u << (of(48 + c) & 3); ++i) b.put(of(80 + 8 * c + i) + 1, 8);
      }
      const int bits = VorbisBits::bitsOf(of(210) - 1);
      b.put(of(208) - 1, 2), b.put(uint32_t(bits), 4);
      for (uint32_t i = 0; i < posts && i < 63; ++i) b.put(of(211 + i), bits);
    }
    b.put(1, 6);
    for (size_t k = 6; k < 8; ++k) {
      const size_t r = parts[k];
      const auto of = [&](size_t i) { return word(r + 4 * i); };
      b.put(of(0), 16), b.put(of(1), 24), b.put(of(2), 24), b.put(of(3) - 1, 24), b.put(of(4) - 1, 6), b.put(of(5), 8);
      uint32_t books = 0;
      if (of(4) > 64) return {};
      for (uint32_t i = 0; i < of(4); ++i) {
        const uint32_t s = of(6 + i);
        b.put(s & 7, 3), b.put(s > 7, 1);
        if (s > 7) b.put(s >> 3, 5);
        books += uint32_t(__builtin_popcount(s & 0xFF));
      }
      for (uint32_t i = 0; i < books; ++i) b.put(of(70 + i), 8);
    }
    b.put(1, 6);
    for (size_t k = 2; k < 4; ++k) {
      const size_t m = parts[k];
      const auto of = [&](size_t i) { return word(m + 4 * i); };
      if (of(0) != 1 || of(289) > 1) return {};
      b.put(0, 16), b.put(0, 1), b.put(of(289), 1);
      if (of(289)) b.put(0, 8), b.put(of(290), 1), b.put(of(546), 1);
      b.put(0, 2), b.put(0, 8), b.put(of(257), 8), b.put(of(273), 8);
    }
    b.put(1, 6);
    for (size_t k = 0; k < 2; ++k) b.put(word(parts[k]), 1), b.put(word(parts[k] + 4), 16), b.put(word(parts[k] + 8), 16), b.put(word(parts[k] + 12), 8);
    b.put(1, 1);
    return b.out;
  }
  return {};
}
// The older kind: each table by its own name, and in the program a list of them, with a tree to be walked bit by bit.
std::vector<uint8_t> tablesListed(const std::vector<uint8_t>& program, const std::vector<uint8_t>& said) {
  constexpr uint32_t kAt = 0x8C010000;
  const size_t size = program.size() & ~size_t(3);
  const auto place = [&](uint32_t pointer, size_t bytes) -> size_t { return pointer >= kAt && !(pointer & 1) && uint64_t(pointer - kAt) + bytes <= size ? pointer - kAt : 0; };
  VorbisBits b;
  size_t at = 8;
  const int count = said[7] + 1;
  b.put(said[7], 8);
  for (int k = 0; k < count; ++k) {
    const size_t end = std::find(said.begin() + long(std::min(at, said.size())), said.end(), 0) - said.begin();
    if (end >= said.size() || end < at + 8 || std::memcmp(&said[at], "BCV", 3)) return {};
    std::vector<uint8_t> name(said.begin() + long(at) + 2, said.begin() + long(end) + 1);
    name[0] = 0, at = end + 1;
    bool found = false;
    for (auto here = program.begin(); !found && (here = std::search(here, program.end(), name.begin(), name.end())) != program.end(); ++here) {
      const uint32_t pointer = kAt + uint32_t(here - program.begin()) + 1;
      for (size_t e = 0; e + 36 <= size && !found; e += 4) {
        if (le32(program.data() + e) != pointer) continue;
        const uint32_t dimensions = le32(program.data() + e + 4), entries = le32(program.data() + e + 8);
        if (!dimensions || dimensions > 16 || !entries || entries > 0x7FFF) continue;
        const size_t values = place(le32(program.data() + e + 16), size_t(entries) * dimensions * 4), zero = place(le32(program.data() + e + 28), 2), one = place(le32(program.data() + e + 32), 2);
        if (!zero || !one) continue;
        std::vector<uint8_t> lengths(entries);
        std::vector<std::pair<int, int>> open{{0, 0}};
        bool good = true;
        while (!open.empty() && good) {
          const auto [node, depth] = open.back();
          open.pop_back();
          for (const size_t side : {zero, one}) {
            const size_t w = side + 2 * size_t(node);
            const int next = w + 2 <= size ? int16_t(le16(program.data() + w)) : 0x7FFF;
            if (next > 0) { good = good && next < int(entries) && depth < 31 && next > node; if (good) open.emplace_back(next, depth + 1); }
            else if (-next < int(entries)) lengths[size_t(-next)] = uint8_t(depth + 1);
            else good = false;
          }
        }
        if (!good) continue;
        std::vector<int> few;
        int parts = 0;
        if (values) {
          uint32_t base = 1;
          const auto power = [&](uint32_t n) {
            uint64_t all = 1;
            for (uint32_t d = 0; d < dimensions; ++d) all *= n;
            return all;
          };
          while (power(base + 1) <= entries) ++base;
          std::vector<float> v(base);
          for (uint32_t i = 0; i < base; ++i) std::memcpy(&v[i], program.data() + values + size_t(i) * dimensions * 4, 4);
          const auto whole = [&] {
            for (const float f : v) if (std::ldexp(f, parts) != std::floor(std::ldexp(f, parts))) return false;
            return true;
          };
          while (parts < 12 && !whole()) ++parts;
          for (const float f : v) {
            if (!(std::abs(f) < 8192)) return {};
            few.push_back(int(std::ldexp(f, parts)));
          }
        }
        b.book(int(dimensions), lengths, few, parts);
        found = true;
      }
    }
    if (!found) return {};
  }
  for (; at < said.size(); ++at) b.put(said[at], 8);
  return b.out;
}
class MendedOgg : public Source {
public:
  MendedOgg(std::shared_ptr<Source> file, std::vector<uint8_t> head, int64_t old) : file_(std::move(file)), head_(std::move(head)), old_(old) {}
  int64_t size() const override { return file_->size() - old_ + int64_t(head_.size()); }
  bool read(int64_t offset, void* destination, size_t length) override {
    if (offset < 0 || offset > size() || int64_t(length) > size() - offset) return false;
    auto* out = static_cast<uint8_t*>(destination);
    for (; length && offset < int64_t(head_.size()); --length) *out++ = head_[size_t(offset++)];
    return !length || file_->read(offset - int64_t(head_.size()) + old_, out, length);
  }

private:
  std::shared_ptr<Source> file_;
  std::vector<uint8_t> head_;
  int64_t old_;
};
bool sneoOgg(Source& file, uint8_t (&h)[58]) {
  return file.size() >= 256 && file.read(0, h, sizeof h) && h[26] == 1 && (h[27] == 17 || h[27] == 30) && !std::memcmp(h + 28, "\1vorbissneo", 11);
}
std::shared_ptr<Source> mendedOgg(const std::shared_ptr<Source>& file, const std::function<std::vector<uint8_t>(const std::vector<uint8_t>&)>& tables) {
  uint8_t h[58];
  if (!sneoOgg(*file, h)) return file;
  const int64_t old = 28 + h[27];
  if (h[27] == 17) {
    std::memset(h + 44, 0, 12);
    h[56] = 0xB8, h[57] = 1, h[27] = 30;
  }
  std::memset(h + 35, 0, 4);
  // The second page: a remark, and the tables' name in their place.
  uint8_t page[27 + 255];
  if (!file->read(old, page, 27) || std::memcmp(page, "OggS", 4) || !file->read(old + 27, page + 27, page[26])) return file;
  std::vector<std::vector<uint8_t>> packets(1);
  int64_t at = old + 27 + page[26];
  for (int i = 0; i < page[26]; ++i) {
    const size_t n = page[27 + i], had = packets.back().size();
    packets.back().resize(had + n);
    if (n && !file->read(at, packets.back().data() + had, n)) return file;
    at += int64_t(n);
    if (n < 255) packets.emplace_back();
  }
  if (packets.size() != 3 || !packets[2].empty()) return file;
  const std::vector<uint8_t> found = tables(packets[1]);
  if (found.empty()) return file;
  std::vector<uint8_t> head(h, h + sizeof h), second(page, page + 26);
  const std::vector<uint8_t>* said[2] = {&packets[0], &found};
  size_t pieces = 0;
  for (const auto* packet : said) pieces += packet->size() / 255 + 1;
  if (pieces > 255) return file;
  second.push_back(uint8_t(pieces));
  for (const auto* packet : said) second.insert(second.end(), packet->size() / 255, 255), second.push_back(uint8_t(packet->size() % 255));
  for (const auto* packet : said) second.insert(second.end(), packet->begin(), packet->end());
  for (std::vector<uint8_t>* one : {&head, &second}) {
    std::memset(one->data() + 22, 0, 4);
    const uint32_t sum = oggSum(one->data(), one->size());
    for (int i = 0; i < 4; ++i) (*one)[size_t(22 + i)] = uint8_t(sum >> (8 * i));
  }
  head.insert(head.end(), second.begin(), second.end());
  return std::make_shared<MendedOgg>(file, std::move(head), at);
}

class Archives : public Container {
public:
  explicit Archives(std::shared_ptr<Container> base) : base_(std::move(base)), files_(base_->files()) {
    if (const auto sign = base_->notes.find("amiga"); sign != base_->notes.end()) notes["amiga"] = sign->second;  // (what the disk is known by)
    if (amigaCd(*base_)) notes["amigacd"] = std::make_shared<bool>(true);
  }
  const char* format() const override { return base_->format(); }
  // A disc (GameCube, Wii, Wii U) whose archives stay closed until something in them is asked for: each then is opened alone. Whoever wants the
  // whole list gets it as it always was, from a second reading with everything open.
  struct Closed {};
  Archives(std::shared_ptr<Container> base, Closed) : base_(std::move(base)), files_(base_->files()), closed_(true) {}
  Archives(Archives& disc, const Entry& holder) : base_(std::shared_ptr<Container>(), &disc), files_(disc.files_), inside_(holder.path + "/") { files_.push_back(holder); }
  const std::vector<Entry>& files() const override { return waiting_.empty() ? files_ : whole().files_; }
  const std::vector<Entry>& listed() const override { return files_; }
  std::vector<Entry> under(const std::string& folder) const override {
    if (waiting_.empty()) return Container::under(folder);
    std::vector<Entry> out;
    for (const Entry& e : files_) if (e.path.compare(0, folder.size(), folder) == 0) out.push_back(e);
    for (const auto& [name, holder] : waiting_) {
      const std::string within = holder.path + "/";
      if (within.compare(0, folder.size(), folder) != 0 && folder.compare(0, within.size(), within) != 0) continue;
      const Archives& inside = part(name, holder);
      for (size_t i = files_.size() + 1; i < inside.files_.size(); ++i) if (const Entry& e = inside.files_[i]; e.path.compare(0, folder.size(), folder) == 0) out.push_back(e);
    }
    return out;
  }
  // (Everything open, in the order it always had.)
  void lookAll() {
    const size_t before = base_->files().size();
    if (look(0)) look(before);
  }
  std::shared_ptr<Source> image() override { return base_->image(); }
  std::shared_ptr<Source> open(const Entry& entry) override {
    auto source = openAsItIs(entry);
    return source && hasSuffix(entry.path, ".ogg") ? mendedOgg(source, [this](const std::vector<uint8_t>& said) { return tables(said); }) : source;
  }
  // The tables of a Dreamcast game's songs (mendedOgg), by what stands in their place.
  std::vector<uint8_t> tables(const std::vector<uint8_t>& said) {
    std::lock_guard lock(tablesMutex_);
    if (const auto had = tables_.find(said); had != tables_.end()) return had->second;
    std::vector<uint8_t>& out = tables_[said];
    const Entry* first = find("1ST_READ.BIN");
    auto file = first && first->size < (16 << 20) ? openAsItIs(*first) : nullptr;
    std::vector<uint8_t> program(file ? size_t(first->size) : 0);
    if (said.size() < 11 || std::memcmp(said.data(), "\5vorbis", 7) || program.empty() || !file->read(0, program.data(), program.size())) return out;
    if (!std::memcmp(said.data() + 8, "BCV_", 4)) out = tablesListed(program, said);
    else if (said.size() == 11 && !said[9]) out = tablesNamed(program, reinterpret_cast<const char*>(said.data() + 7));
    return out;
  }
  std::shared_ptr<Source> openAsItIs(const Entry& entry) {
    if (!waiting_.empty()) {
      {
        std::lock_guard lock(lateMutex_);
        if (whole_) {
          // (A song found by its place is known to whoever found it: the whole list has to find it as well, or it has no file to read it from.)
          if (madeUp(entry.path) != std::string::npos) whole_->find(entry.path);
          return whole_->openAsItIs(entry);
        }
      }
      // (A song found by its place in a file is made here, from that file.)
      if (const auto at = madeUp(entry.path) == std::string::npos ? holderOf(lowerCase(entry.path)) : waiting_.end(); at != waiting_.end()) return part(at->first, at->second).openAsItIs(entry);
    }
    Entry holder;
    if (entry.path == kWholeDisc) return base_->image();
    if (entry.path.find(kBothSides) != std::string::npos) return nullptr;  // (two songs, not a file: the player opens each)
    if (entry.path.rfind(kAmigaCd, 0) == 0 && madeUp(entry.path) == std::string::npos) return amigaFile(entry.path);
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
        if (sound.codec == 'y' || sound.codec == 't' || sound.codec == 'i') if (const Entry* other = find(rightSide(parent->path))) right = open(*other);
        if (!sound.beside.empty() && sound.beside[0] != '=') if (const Entry* other = find(parent->path.substr(0, parent->path.rfind('.') + 1) + sound.beside)) right = open(*other);
        if (sound.codec == 'g' || sound.codec == 'j') return openParts(*this, parent->path, sound);
        return !file ? nullptr : pieces.empty() ? openRaw(file, sound, right) : openJoined(file, pieces);
      }
    }
    if (const auto lsd = lsd_.find(entry.path); lsd != lsd_.end()) {
      const Entry* parent = find(entry.path.substr(0, entry.path.rfind('/')));
      auto file = parent ? open(*parent) : nullptr;
      std::vector<uint8_t> bytes = file ? unLsd(*file, lsd->second, size_t(lsd->second.size)) : std::vector<uint8_t>();
      // (Their recordings say two bytes more than they have.)
      if (bytes.size() > 0x40 && !std::memcmp(&bytes[0], "RIFF", 4) && !std::memcmp(&bytes[0x26], "data", 4)) {
        const uint32_t room = uint32_t(bytes.size() - 0x2E);
        if (le32(&bytes[0x2A]) == room + 2) for (int i = 0; i < 4; ++i) bytes[size_t(0x2A + i)] = uint8_t(room >> (8 * i));
      }
      return int64_t(bytes.size()) == lsd->second.size ? std::make_shared<Bytes>(std::move(bytes)) : nullptr;
    }
    const auto zipped = zipped_.find(entry.path);
    if (zipped != zipped_.end()) {
      auto parent = open(zipped->second.first);
      return parent ? openZipEntry(parent, zipped->second.second, "") : nullptr;
    }
    {
      std::lock_guard lock(mutex_);
      const auto found = parents_.find(entry.path);
      if (found == parents_.end() && !inside_.empty() && entry.path.compare(0, inside_.size(), inside_) == 0) return nullptr;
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
    if (mark == std::string::npos && path.rfind(kAmigaCd, 0) == 0 && notes.count("amigacd")) {
      const auto bytes = const_cast<Archives*>(this)->amigaFile(path);
      if (!bytes) return nullptr;
      std::lock_guard lock(mutex_);
      return &made_.emplace(path, Entry{path, 0, bytes->size()}).first->second;
    }
    if (mark == std::string::npos && !waiting_.empty()) {
      if (const auto at = holderOf(path); at != waiting_.end()) return part(at->first, at->second).findFolded(path);
    }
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
    if (parent && (chipSongPath(path) || path.compare(mark, 8, "/@score~") == 0 || path.compare(mark, 7, kBothSides) == 0 || hasSuffix(path, ".eapieces"))) {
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

  // (The last two stay: a song is opened several times while it is judged.)
  std::shared_ptr<Source> amigaFile(const std::string& path) {
    {
      std::lock_guard lock(mutex_);
      for (const auto& [name, source] : unpacked_) if (name == path) return source;
    }
    auto bytes = amigaCdFile(*base_, path);
    if (bytes.empty()) return nullptr;
    auto all = std::make_shared<Bytes>(std::move(bytes));
    std::lock_guard lock(mutex_);
    if (unpacked_.size() >= 2) unpacked_.erase(unpacked_.begin());
    unpacked_.emplace_back(path, all);
    return all;
  }

  // False when nothing new turned up.
  bool look(size_t from) {
    const size_t until = files_.size();
    for (size_t i = from; i < until; ++i) {
      const Entry entry = files_[i];
      const std::string kind = extensionOf(entry.path);
      if (closed_ && entry.size >= 0x40 && (kind == "szs" || kind == "arc" || kind == "carc" || kind == "rarc" || kind == "u8")) {
        std::string name = lowerCase(entry.path);
        std::replace(name.begin(), name.end(), '\\', '/');
        waiting_.emplace(name.substr(std::min(name.size(), name.find_first_not_of('/'))), entry);
        continue;
      }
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
      if ((kind == "rql" || kind == "cb" || (kind == "bin" && hasSuffix(lowerCase(entry.path), "arcdir.bin"))) && entry.size > 0x1000) {
        std::vector<Entry> inside;
        if (auto source = open(entry)) kind == "rql" ? addRql(*source, entry.path, inside) : kind == "cb" ? addCabinet(*source, entry.path, inside) : addArcDir(*source, entry.path, inside);
        for (Entry& e : inside) if (parents_.emplace(e.path, entry).second) files_.push_back(std::move(e));
        continue;
      }
      if (kind.size() == 3 && kind[0] == '0' && kind[1] == '0' && std::isdigit(static_cast<unsigned char>(kind[2])) && lowerCase(entry.path.substr(entry.path.rfind('/') + 1)).rfind("file", 0) == 0) {
        const std::string stem = entry.path.substr(0, entry.path.size() - 3);
        const Entry *list = find(stem + "bin"), *text = find(stem + "txt");
        std::vector<Entry> inside;
        auto source = list ? open(entry) : nullptr;
        auto bin = source ? open(*list) : nullptr;
        auto txt = bin && text ? open(*text) : nullptr;
        if (bin) addFilelist(*source, entry.path, *bin, txt.get(), inside);
        // (Athens 2004 on the PlayStation 2: a commentator's lines; its few songs lie among the other files and are searched for.)
        uint8_t first = 0;
        if (inside.size() < 3 && bin && bin->read(0, &first, 1) && first) inside.clear();
        for (Entry& e : inside) if (parents_.emplace(e.path, entry).second) files_.push_back(std::move(e));
        continue;
      }
      if (kind == "tre" && entry.size > (1 << 20)) {
        std::vector<Entry> inside;
        if (auto source = open(entry)) addTree(*source, entry.path, 0, entry.size, 0, inside);
        for (Entry& e : inside) if (parents_.emplace(e.path, entry).second) files_.push_back(std::move(e));
        if (!inside.empty()) continue;
      }
      if (kind == "000" && lowerCase(entry.path.substr(entry.path.rfind('/') + 1)) == "audio.000") {
        const std::string stem = entry.path.substr(0, entry.path.size() - 3);
        const Entry* list = find(stem + "dfs");
        std::vector<Entry> inside;
        auto source = list ? open(entry) : nullptr;
        auto names = source ? open(*list) : nullptr;
        if (names) addDfs(*source, entry.path, *names, inside);
        for (Entry& e : inside) if (parents_.emplace(e.path, entry).second) files_.push_back(std::move(e));
        if (!inside.empty()) continue;
      }
      if (kind == "bin" && entry.size > 0x1000 && lowerCase(entry.path).find("/s") != std::string::npos && lowerCase(entry.path).find("_bgm.bin") != std::string::npos) {
        std::vector<Entry> inside;
        if (auto source = open(entry)) addOggPack(*source, entry.path, inside);
        for (Entry& e : inside) if (parents_.emplace(e.path, entry).second) files_.push_back(std::move(e));
        if (!inside.empty()) continue;
      }
      if (kind == "zsd" && entry.size > 0x100000) {
        std::vector<Entry> inside;
        if (auto source = open(entry)) addZsnd(*source, entry.path, inside);
        for (Entry& e : inside) if (parents_.emplace(e.path, entry).second) files_.push_back(std::move(e));
        if (!inside.empty()) continue;
      }
      if (kind == "blt" || (kind == "adp" && entry.size > (2 << 20))) {
        std::vector<Entry> inside;
        if (auto source = open(entry)) {
          int number = 0;
          for (const BoltItem& i : boltItems(*source)) if (++number; discSound(*source, i.at + i.size / 64 * 32)) inside.push_back({entry.path + "/Song " + std::to_string(number) + ".adp", i.at, i.size});
        }
        for (Entry& e : inside) if (parents_.emplace(e.path, entry).second) files_.push_back(std::move(e));
        if (!inside.empty()) continue;
      }
      // (Cel Damage's songs are the GameCube's own kind, ".adp", under another ending: of 32 bytes the third and fourth are the first and second again.)
      if (kind == "xma" && entry.size > 0x10000) {
        auto source = open(entry);
        if (source && discSound(*source, 0x8000)) {
          const size_t from = entry.path.rfind('/') + 1;
          Entry e{entry.path + "/" + entry.path.substr(from, entry.path.size() - from - 3) + "adp", 0, entry.size};
          if (parents_.emplace(e.path, entry).second) files_.push_back(std::move(e));
          continue;
        }
      }
      if ((kind == "fsys" && entry.path.find("stm_") != std::string::npos) || (kind == "mpk" && entry.size > 0x100000) || (kind == "ast" && entry.size > 0x400000)) {
        std::vector<Entry> inside;
        if (auto source = open(entry)) kind == "fsys" ? addFsys(*source, entry.path, inside) : kind == "ast" ? addAst(*source, entry.path, inside) : addMpak(*source, entry.path, inside);
        for (Entry& e : inside) if (parents_.emplace(e.path, entry).second) files_.push_back(std::move(e));
        if (!inside.empty()) continue;
      }
      if (uint8_t sign[4]; (kind == "rkv" || kind == "dat") && entry.size > 0x100000) {
        auto source = open(entry);
        std::vector<Entry> inside;
        if (source && source->read(0, sign, sizeof sign)) {
          if (kind == "rkv") addRkv(*source, entry.path, inside);
          else if (!std::memcmp(sign, "Cstr", 4)) addCstr(*source, entry.path, inside);
        }
        for (Entry& e : inside) if (parents_.emplace(e.path, entry).second) files_.push_back(std::move(e));
        if (!inside.empty()) continue;
      }
      if (uint8_t sign[6]; kind == "arc" && entry.size > 0x1000) {
        auto source = open(entry);
        if (source && source->read(0, sign, sizeof sign) && !std::memcmp(sign, "SARC\1", 6)) {
          std::vector<Entry> inside;
          addSarc(*source, entry.path, inside);
          for (Entry& e : inside) if (parents_.emplace(e.path, entry).second) files_.push_back(std::move(e));
          continue;
        }
        const Entry* names = source && (!std::memcmp(sign, "LSD\x1A", 4) || !std::memcmp(sign, "RIFF", 4)) ? find(entry.path.substr(0, entry.path.size() - 3) + "BIN") : nullptr;
        if (auto list = names ? open(*names) : nullptr) {
          for (const auto& [name, member] : lsdMembers(*list, *source)) {
            if (lsd_.emplace(entry.path + "/" + name, member).second) files_.push_back({entry.path + "/" + name, 0, member.size});
          }
          continue;
        }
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
      else if (std::memcmp(head, "RADCORE ", 8) == 0 || std::memcmp(head, "ATG CORE", 8) == 0) addRcf(*source, entry.path, inside);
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
      else if (kind == "img" && std::memcmp(head, "PACK", 4) == 0) addPackImage(*source, entry.path, inside);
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
  using Waiting = std::map<std::string, Entry>;
  // Which closed archive a path leads into.
  Waiting::const_iterator holderOf(const std::string& path) const {
    for (size_t slash = path.find('/'); slash != std::string::npos; slash = path.find('/', slash + 1)) {
      if (const auto at = waiting_.find(path.substr(0, slash)); at != waiting_.end()) return at;
    }
    return waiting_.end();
  }
  Archives& part(const std::string& name, const Entry& holder) const {
    std::lock_guard lock(lateMutex_);
    auto& kept = parts_[name];
    if (!kept) {
      kept = std::make_unique<Archives>(const_cast<Archives&>(*this), holder);
      const size_t from = kept->files_.size();
      if (kept->look(from - 1)) kept->look(from);
    }
    return *kept;
  }
  Archives& whole() const {
    std::lock_guard lock(lateMutex_);
    if (!whole_) {
      whole_ = std::make_unique<Archives>(base_);
      whole_->lookAll();
    }
    return *whole_;
  }

  bool closed_ = false;
  Waiting waiting_;
  mutable std::recursive_mutex lateMutex_;
  mutable std::map<std::string, std::unique_ptr<Archives>> parts_;
  mutable std::unique_ptr<Archives> whole_;
  std::string inside_;  // the one archive this is about, when it is a part of another
  std::shared_ptr<Container> base_;
  std::vector<Entry> files_;
  std::map<std::string, std::pair<Entry, ZipEntry>> zipped_;
  std::map<std::string, FusePair> pairs_;
  std::map<std::string, int64_t> volumes_;  // (how big each is when it is unpacked)
  std::set<std::string> yaz0_;  // (which of those are Nintendo's packing)
  std::set<std::pair<std::string, int64_t>> inVolumes_;
  std::vector<std::pair<std::string, std::shared_ptr<Source>>> unpacked_;
  mutable std::mutex mutex_;
  std::map<std::string, Lsd> lsd_;
  std::mutex tablesMutex_;
  std::map<std::vector<uint8_t>, std::vector<uint8_t>> tables_;
  mutable std::unordered_map<std::string, size_t> index_;
  mutable size_t indexed_ = 0;
  mutable std::map<std::string, Entry> parents_, made_;
};

} // namespace

std::vector<uint8_t> unpackedYaz0(Source& file, size_t most) { return unYaz0(file, most); }

std::unique_ptr<Container> withArchives(std::unique_ptr<Container> base) {
  if (!base) return nullptr;
  const std::string format = base->format();
  std::shared_ptr<Container> disc = std::move(base);
  const bool closed = format == "GameCube" || format == "Wii" || format == "Wii U";
  auto all = closed ? std::make_unique<Archives>(disc, Archives::Closed{}) : std::make_unique<Archives>(disc);
  all->lookAll();
  return all;
}

} // namespace gamemusic
