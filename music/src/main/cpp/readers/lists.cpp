// Archives whose list of files is simple: Ubisoft's .FAT beside a .BIG, and the .DAT files of Angel Studios / Rockstar
// San Diego (DAVE with names, Hash without).
#include "readers.h"

#include <algorithm>
#include <cstring>

namespace gamemusic {

namespace {

uint32_t word(const uint8_t* p) { return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24; }

constexpr uint32_t kMany = 200000;

} // namespace

// R-Type Final: a .DAT with a .FAT beside it. From 256 on, each line is a place, a size, what it is and where its name lies.
// The streams of Jak 3 and Jak X: "VGWADDIR", then eight bytes a stream: its name, two times four letters packed into 21
// bits each; whether it is in stereo, and the same in every language; and where it begins, in pieces of 32 KB.
void addVagWad(Source& list, int64_t size, const std::string& path, std::vector<Entry>& inside) {
  uint8_t h[16];
  if (list.size() > (1 << 20) || !list.read(0, h, sizeof h) || std::memcmp(h, "VGWADDIR", 8) != 0) return;
  const uint32_t count = word(h + 12);
  if (!count || count > kMany || 16 + int64_t(count) * 8 > list.size()) return;
  std::vector<uint8_t> b(size_t(count) * 8);
  if (!list.read(16, b.data(), b.size())) return;
  const bool every = path.size() > 3 && (path[path.size() - 1] | 32) == 't';
  std::vector<std::pair<int64_t, std::string>> found;
  for (uint32_t i = 0; i < count; ++i) {
    const uint32_t low = word(&b[size_t(i) * 8]), high = word(&b[size_t(i) * 8 + 4]);
    if ((high >> 11 & 1) != uint32_t(every)) continue;
    const uint64_t both = uint64_t(high) << 32 | low;
    std::string name;
    for (uint32_t part : {uint32_t(both >> 21 & 0x1FFFFF), uint32_t(both & 0x1FFFFF)}) {
      std::string four(4, ' ');
      for (int k = 3; k >= 0; --k) four[size_t(k)] = " ABCDEFGHIJKLMNOPQRSTUVWXYZ-0123456789"[part % 38], part /= 38;
      name += four;
    }
    while (!name.empty() && name.back() == ' ') name.pop_back();
    if (!name.empty()) found.emplace_back(int64_t(high >> 16) << 15, name);
  }
  std::sort(found.begin(), found.end());
  for (size_t i = 0; i < found.size(); ++i) {
    const int64_t end = i + 1 < found.size() ? found[i + 1].first : size;
    if (end > size || end <= found[i].first) continue;
    inside.push_back({path + "/" + found[i].second + ".vag", found[i].first, end - found[i].first});
  }
}

void addNamedFat(Source& list, int64_t size, const std::string& path, std::vector<Entry>& inside) {
  if (list.size() < 0x110 || list.size() > (16 << 20)) return;
  std::vector<uint8_t> b(size_t(list.size()));
  if (!list.read(0, b.data(), b.size()) || std::memcmp(b.data(), "FAT ", 4) != 0) return;
  const uint32_t count = word(&b[4]);
  if (count > kMany || 0x100 + size_t(count) * 16 > b.size()) return;
  b.push_back(0);
  for (uint32_t i = 0; i < count; ++i) {
    const uint8_t* e = &b[0x100 + size_t(i) * 16];
    const uint32_t from = word(e), length = word(e + 4), name = word(e + 12);
    if (int64_t(from) + length > size || name >= b.size()) return;
    std::string called(reinterpret_cast<const char*>(&b[name]));
    std::replace(called.begin(), called.end(), '\\', '/');
    if (length && !called.empty()) inside.push_back({path + "/" + called, int64_t(from), int64_t(length)});
  }
}

// Prince of Persia, TMNT, Horsez: each line its own place in the list, place and size in the .BIG, a zero, the length of the
// name and the name.
void addFat(Source& list, int64_t size, const std::string& path, std::vector<Entry>& inside) {
  if (list.size() < 24 || list.size() > (16 << 20)) return;
  std::vector<uint8_t> b(size_t(list.size()));
  if (!list.read(0, b.data(), b.size())) return;
  for (size_t at = 0; at + 20 < b.size();) {
    const uint32_t here = word(&b[at]), from = word(&b[at + 4]), length = word(&b[at + 8]), name = word(&b[at + 16]);
    if (here != at || name < 2 || name > 400 || at + 20 + name > b.size() || int64_t(from) + length > size) return;
    std::string called(reinterpret_cast<const char*>(&b[at + 20]), name - 1);
    std::replace(called.begin(), called.end(), '\\', '/');
    if (length) inside.push_back({path + "/" + called, int64_t(from), int64_t(length)});
    at += 20 + name;
  }
}

// Midnight Club, Red Dead Revolver, SpyHunter 2.
void addDave(Source& file, const std::string& path, std::vector<Entry>& inside) {
  uint8_t head[16];
  if (!file.read(0, head, sizeof head)) return;
  const bool names = std::memcmp(head, "DAVE", 4) == 0;
  const uint32_t count = word(head + 4);
  if (!count || count > kMany) return;
  const size_t each = names ? 16 : 12;
  std::vector<uint8_t> table(count * each);
  if (!file.read(0x800, table.data(), table.size())) return;
  std::vector<uint8_t> text;
  if (names) {
    const uint32_t from = word(head + 8), length = word(head + 12);
    if (length > (64 << 20) || int64_t(0x800) + from + length > file.size()) return;
    text.resize(size_t(length) + 1);
    if (!file.read(int64_t(0x800) + from, text.data(), length)) return;
  }
  for (uint32_t i = 0; i < count; ++i) {
    const uint8_t* e = &table[i * each];
    const int64_t from = word(e + 4), length = word(e + 8);
    if (from + length > file.size() || length < 0x800) continue;
    std::string name;
    if (names) {
      // (What is packed is never sound.)
      if (word(e) >= text.size() || word(e + 12) != length) continue;
      name = reinterpret_cast<const char*>(&text[word(e)]);
      std::replace(name.begin(), name.end(), '\\', '/');
    } else {
      uint8_t begins[4];
      if (!file.read(from, begins, 4)) continue;
      const char* kind = std::memcmp(begins, "STMA", 4) == 0 ? ".stm" : std::memcmp(begins, "RSTM", 4) == 0 ? ".rsm" : std::memcmp(begins, "VAGp", 4) == 0 ? ".vag" : nullptr;
      if (!kind) continue;
      char number[24];
      std::snprintf(number, sizeof number, "%08x", word(e));
      name = std::string(number) + kind;
    }
    if (!name.empty()) inside.push_back({path + "/" + name, from, length});
  }
}

} // namespace gamemusic
