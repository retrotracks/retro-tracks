// Harmonix's games (Rock Band, Guitar Hero I-II, Dance Central …): their archives (a .hdr list and .ark parts), their
// song lists (.dtb) and their songs (.mogg: Ogg Vorbis with every instrument on channels of its own, encrypted from
// Rock Band 2's downloads on).
//
// The song keys are not part of Retro Tracks: they are read from a key file the player imports (harmonix.keys, lines of
// "name = hex"), as the Switch's are. The way the keys are worked out of each song follows themethod3 by Dark
// (https://github.com/DarkRTA/themethod3, GPL-3.0), after Maxton's and LocalH's work.
#include "readers.h"

#include "../gamemusic/aes.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <map>
#include <mutex>

namespace gamemusic {

namespace {

// ---- Harmonix's scrambling of lists (the archive's .hdr, the .dtb files) -----------------------------------------
int32_t cryptRound(int32_t key) {
  const int32_t q = key / 0x1F31D;
  int32_t r = (key - q * 0x1F31D) * 0x41A7 - q * 0xB14;
  if (r <= 0) r += 0x7FFFFFFF;
  return r;
}

// The bytes after the first four (the key), unscrambled.
std::vector<uint8_t> unscrambled(const uint8_t* data, size_t size, uint8_t xorWith) {
  if (size < 4) return {};
  int32_t key = int32_t(le32(data));
  std::vector<uint8_t> out(data + 4, data + size);
  for (uint8_t& b : out) {
    key = cryptRound(key);
    b ^= uint8_t(key) ^ xorWith;
  }
  return out;
}

// A cursor over bytes that fails rather than reads past the end.
struct Cursor {
  const std::vector<uint8_t>& d;
  size_t at = 0;
  bool ok = true;
  uint32_t u32() {
    if (at + 4 > d.size()) return ok = false, 0;
    const uint32_t v = le32(&d[at]);
    at += 4;
    return v;
  }
  uint64_t u64() {
    const uint64_t lo = u32(), hi = u32();
    return lo | hi << 32;
  }
  bool skip(uint64_t n) {
    if (n > d.size() - std::min(at, d.size())) return ok = false;
    at += size_t(n);
    return true;
  }
  std::string text() {
    const uint32_t n = u32();
    if (!ok || n > 4096 || at + n > d.size()) return ok = false, std::string();
    std::string s(reinterpret_cast<const char*>(&d[at]), n);
    at += n;
    return s;
  }
};

struct ArkFile {
  std::string path;
  int part = 0;
  int64_t offset = 0, size = 0;
};

// The list of an archive, laid out as one of the versions Harmonix used (3 for Guitar Hero, 4-6 for the Rock Bands):
// which of the optional parts are there is found by trying, the list ending exactly where its bytes do (or, second best,
// a little before: Rock Band's PlayStation 2 lists have some bytes of nothing behind).
bool readArk(const std::vector<uint8_t>& d, std::vector<std::string>& parts, std::vector<int64_t>& sizes, std::vector<ArkFile>& files) {
  if (d.size() < 16) return false;
  const uint32_t version = le32(d.data());
  if (version < 3 || version > 10) return false;
  for (int pass = 0; pass < 2; ++pass)
  for (int flags = 0; flags < 64; ++flags) {
    const size_t slack = pass ? 4096 : 0;
    const bool hashes = flags & 1, second = flags & 2, wide = flags & 4, named = flags & 8, sums = flags & 16, big = flags & 32;
    if ((hashes || sums) && version < 6) continue;
    if (named && version < 5) continue;
    Cursor c{d, 4};
    if (hashes) {
      const uint32_t n = c.u32();
      if (n > 64) continue;
      c.skip(uint64_t(n) * 16);
    }
    const uint32_t count = c.u32();
    if (!c.ok || count == 0 || count > 256) continue;
    if (second && c.u32() != count) continue;
    std::vector<int64_t> partSizes(count);
    for (auto& s : partSizes) s = int64_t(wide ? c.u64() : c.u32());
    std::vector<std::string> partNames;
    if (named) {
      const uint32_t n = c.u32();
      if (n != count) continue;
      for (uint32_t i = 0; i < n && c.ok; ++i) partNames.push_back(c.text());
    }
    if (sums) {
      const uint32_t n = c.u32();
      if (n > 256) continue;
      c.skip(uint64_t(n) * 4);
    }
    const uint32_t tableSize = c.u32();
    if (!c.ok || tableSize > d.size()) continue;
    const size_t table = c.at;
    if (!c.skip(tableSize)) continue;
    const uint32_t names = c.u32();
    if (!c.ok || names > 1000000 || uint64_t(names) * 4 > d.size() - c.at) continue;
    std::vector<uint32_t> nameAt(names);
    bool fine = true;
    for (auto& n : nameAt) fine &= (n = c.u32()) < tableSize;
    const uint32_t count2 = c.u32();
    const size_t step = big ? 24 : 20;
    if (!fine || !c.ok || count2 == 0 || uint64_t(count2) * step > d.size() - c.at || d.size() - c.at - uint64_t(count2) * step > slack) continue;
    int64_t total = 0;
    for (int64_t s : partSizes) total += s;
    auto nameOf = [&](int32_t i) -> std::string {
      if (i < 0 || uint32_t(i) >= names) return {};
      const char* s = reinterpret_cast<const char*>(&d[table + nameAt[size_t(i)]]);
      return std::string(s, strnlen(s, tableSize - nameAt[size_t(i)]));
    };
    std::vector<ArkFile> found;
    for (uint32_t i = 0; i < count2 && fine; ++i) {
      const int64_t offset = int64_t(big ? c.u64() : c.u32());
      const int32_t name = int32_t(c.u32()), folder = int32_t(c.u32());
      const int64_t size = c.u32();
      const uint32_t unpacked = c.u32();
      if (name < 0 || uint32_t(name) >= names || folder >= int32_t(names) || offset < 0 || offset + size > total) { fine = false; break; }
      if (unpacked != 0 || size == 0) continue;  // (packed files: lists and pictures, never songs)
      std::string path = nameOf(name), dir = nameOf(folder);
      if (path.find("__split_ark__") != std::string::npos) continue;
      if (!dir.empty() && dir != ".") path = dir + "/" + path;
      ArkFile f{path, 0, offset, size};
      while (f.part < int(count) && f.offset >= partSizes[size_t(f.part)]) f.offset -= partSizes[size_t(f.part++)];
      if (f.part >= int(count) || f.offset + f.size > partSizes[size_t(f.part)]) continue;  // (one over two parts)
      found.push_back(std::move(f));
    }
    if (!fine || found.empty()) continue;
    parts = std::move(partNames), sizes = std::move(partSizes), files = std::move(found);
    return true;
  }
  return false;
}

// ---- Song lists (.dtb): Harmonix's own Lisp-like data, as a tree -------------------------------------------------
struct Node {
  uint32_t type = 0;
  int32_t number = 0;
  float real = 0;
  std::string text;
  std::vector<Node> kids;
  bool isList() const { return type == 0x10 || type == 0x11 || type == 0x13; }
  double value() const { return type == 1 ? double(real) : double(number); }
  // (key value …): the list starting with [key].
  const Node* get(const char* key) const {
    for (const Node& k : kids)
      if (k.isList() && !k.kids.empty() && !k.kids[0].isList() && k.kids[0].text == key) return &k;
    return nullptr;
  }
};

bool readList(const std::vector<uint8_t>& d, size_t& at, Node& list, int depth) {
  if (depth > 64 || at + 6 > d.size()) return false;
  const size_t count = size_t(d[at] | d[at + 1] << 8);
  at += 6;
  list.kids.resize(count);
  for (Node& n : list.kids) {
    if (at + 4 > d.size()) return false;
    n.type = le32(&d[at]);
    at += 4;
    switch (n.type) {
      case 0x10: case 0x11: case 0x13:
        if (!readList(d, at, n, depth + 1)) return false;
        break;
      case 0x02: case 0x03: case 0x04: case 0x05: case 0x07: case 0x12: case 0x20: case 0x21: case 0x22: case 0x23: case 0x25: {
        if (at + 4 > d.size()) return false;
        const size_t length = le32(&d[at]);
        at += 4;
        if (length > d.size() - at) return false;
        n.text.assign(reinterpret_cast<const char*>(&d[at]), length);
        at += length;
        break;
      }
      case 0x00: case 0x01: case 0x06: case 0x08: case 0x09: case 0x24:
        if (at + 4 > d.size()) return false;
        n.number = int32_t(le32(&d[at]));
        std::memcpy(&n.real, &d[at], 4);
        at += 4;
        break;
      default:
        return false;
    }
  }
  return true;
}

// A .dtb file as it is or scrambled (the first byte of a plain one is 1).
bool readDtb(Source& file, Node& root) {
  const int64_t size = file.size();
  if (size < 8 || size > (32 << 20)) return false;
  std::vector<uint8_t> d(static_cast<size_t>(size));
  if (!file.read(0, d.data(), d.size())) return false;
  for (int attempt = 0; attempt < 3; ++attempt) {
    std::vector<uint8_t> plain = attempt == 0 ? d : unscrambled(d.data(), d.size(), attempt == 1 ? 0 : 0xFF);
    if (plain.empty() || plain[0] != 1) continue;
    size_t at = 1;
    Node tree;
    tree.type = 0x10;
    if (readList(plain, at, tree, 0)) return root = std::move(tree), true;
  }
  return false;
}

struct Song {
  std::string name, artist;
  std::vector<double> pans, vols;
  std::vector<int> crowd;
};

void findSongs(const Node& list, std::map<std::string, Song>& songs) {
  if (!list.kids.empty() && !list.kids[0].isList()) {
    if (const Node* song = list.get("song")) {
      Song s;
      if (const Node* n = list.get("name"); n && n->kids.size() > 1) s.name = n->kids[1].text;
      if (const Node* n = list.get("artist"); n && n->kids.size() > 1) s.artist = n->kids[1].text;
      auto numbers = [](const Node* n, std::vector<double>& out) {
        if (!n || n->kids.size() < 2) return;
        const Node& values = n->kids[1].isList() ? n->kids[1] : *n;
        for (size_t i = n->kids[1].isList() ? 0 : 1; i < values.kids.size(); ++i) out.push_back(values.kids[i].value());
      };
      numbers(song->get("pans"), s.pans);
      numbers(song->get("vols"), s.vols);
      std::vector<double> crowd;
      numbers(song->get("crowd_channels"), crowd);
      for (double c : crowd) s.crowd.push_back(int(c));
      std::string file = list.kids[0].text;
      if (const Node* n = song->get("name"); n && n->kids.size() > 1) file = n->kids[1].text;
      file = lowerCase(file.substr(file.rfind('/') + 1));
      if (!file.empty() && (!s.pans.empty() || !s.name.empty())) songs.emplace(file, std::move(s));
    }
  }
  for (const Node& k : list.kids)
    if (k.isList()) findSongs(k, songs);
}

// Every song list of a game, by the name of the song's file (no folder, no ".mogg"), worked out once.
const std::map<std::string, Song>& songsOf(Container& container) {
  std::lock_guard lock(container.noteLock);
  auto& note = container.notes["harmonix-songs"];
  if (!note) {
    auto songs = std::make_shared<std::map<std::string, Song>>();
    // The real lists before the makers' stand-ins (songs_placeholders, songs_debug): the first name found is kept.
    std::vector<const Entry*> lists;
    for (const Entry& e : container.files()) {
      const std::string low = lowerCase(e.path);
      if (hasSuffix(low, ".dtb") && low.find("songs") != std::string::npos && e.size <= (32 << 20)) lists.push_back(&e);
    }
    auto standIn = [](const Entry* e) {
      const std::string low = lowerCase(e->path);
      return low.find("placeholder") != std::string::npos || low.find("debug") != std::string::npos;
    };
    std::stable_sort(lists.begin(), lists.end(), [&](const Entry* a, const Entry* b) { return standIn(a) < standIn(b); });
    for (const Entry* e : lists) {
      Node root;
      if (auto file = container.open(*e); file && readDtb(*file, root)) findSongs(root, *songs);
    }
    note = songs;
  }
  return *static_cast<std::map<std::string, Song>*>(note.get());
}

// ---- Songs (.mogg) ---------------------------------------------------------------------------------------------
struct MoggKeys {
  bool have0b = false;
  uint8_t ctr0b[16] = {};
  std::map<int, std::array<uint8_t, 16>> hv;  // by song version: 12, 14, 15, 16
  std::array<std::array<uint8_t, 32>, 12> hidden{};
  bool haveHidden = false;
};
std::mutex keysMutex;
MoggKeys moggKeys;

uint32_t lcg(uint32_t x) { return x * 0x19660Du + 0x3C6EF35Fu; }

std::array<uint8_t, 32> masher() {
  std::array<uint8_t, 32> out{};
  uint32_t word = 0xEB;
  for (int i = 0; i < 8; ++i) {
    word = word * 0x19660Eu + 0x3C6EF35Fu;
    for (int b = 0; b < 4; ++b) out[size_t(i * 4 + b)] = uint8_t(word >> (8 * b));
  }
  return out;
}

size_t roll(size_t x) { return (x + 0x13) % 0x20; }

void superShuffle(std::array<uint8_t, 32>& k) {
  auto sw = [&](size_t a, size_t b) { std::swap(k[a], k[b]); };
  for (size_t i = 0; i < 8; ++i) sw(roll(i << 2), i * 4 + 2), sw(roll(i * 4 + 3), i * 4 + 1);
  for (size_t i = 0; i < 8; ++i) sw((7 - i) * 4 + 1, i * 4 + 2), sw((7 - i) * 4, i * 4 + 3);
  for (size_t i = 0; i < 8; ++i) sw(roll((7 - i) * 4 + 1), i * 4 + 2), sw((7 - i) * 4, i * 4 + 3);
  for (size_t i = 0; i < 8; ++i) sw((7 - i) * 4 + 1, i * 4 + 2), sw(roll((7 - i) * 4), i * 4 + 3);
  for (size_t i = 0; i < 8; ++i) sw((7 - i) * 4 + 1, roll(i * 4 + 2)), sw((7 - i) * 4, i * 4 + 3);
  for (size_t i = 0; i < 8; ++i) sw((7 - i) * 4 + 1, i * 4 + 2), sw((7 - i) * 4, roll(i * 4 + 3));
}

int hexDigit(uint8_t h) {
  if (h >= 'a' && h <= 'f') return h - 87;
  if (h >= 'A' && h <= 'F') return h - 0x37;
  return uint8_t(h - 0x30);
}

int32_t shl(int32_t x, int n) { return int32_t(uint32_t(x) << n); }
int32_t rotr8(int32_t x, int n) { const uint8_t v = uint8_t(x); n &= 7; return uint8_t(v >> n | v << ((8 - n) & 7)); }
int32_t rotl8(int32_t x, int n) { const uint8_t v = uint8_t(x); n &= 7; return uint8_t(v << n | v >> ((8 - n) & 7)); }
int32_t isZero(int32_t x) { return x == 0 ? 1 : 0; }

uint8_t oFunc(uint8_t b1, uint8_t b2, uint8_t op) {
  const int32_t a1 = b1, a2 = b2;
  const int s = a2 & 7, t = -a2 & 7;
  const int32_t turn = (a1 >> s) | shl(a1, t);
  int32_t r = 0;
  switch (op) {
    case 0: r = a2 + rotr8(a1, isZero(a2)); break;
    case 1: r = a2 + rotr8(a1, 3); break;
    case 2: r = a2 + rotl8(a1, 1); break;
    case 3: r = a2 ^ turn; break;
    case 4: r = a2 ^ rotl8(a1, 4); break;
    case 5: r = a2 + (a2 ^ rotr8(a1, 3)); break;
    case 6: r = a2 + rotl8(a1, 2); break;
    case 7: r = a2 + isZero(a1); break;
    case 8: r = a2 ^ rotr8(a1, isZero(a2)); break;
    case 9: r = a2 ^ (a2 + rotl8(a1, 3)); break;
    case 10: r = a2 + rotl8(a1, 3); break;
    case 11: r = a2 + rotl8(a1, 4); break;
    case 12: r = a1 ^ a2; break;
    case 13: r = a2 ^ isZero(a1); break;
    case 14: r = a2 ^ (a2 + rotr8(a1, 3)); break;
    case 15: r = a2 ^ rotl8(a1, 3); break;
    case 16: r = a2 ^ rotl8(a1, 2); break;
    case 17: r = a2 + (a2 ^ rotl8(a1, 3)); break;
    case 18: r = a2 + (a1 ^ a2); break;
    case 19: r = a1 + a2; break;
    case 20: r = a2 ^ rotr8(a1, 3); break;
    case 21: r = a2 ^ (a1 + a2); break;
    case 22: r = rotr8(a1, isZero(a2)); break;
    case 23: r = a2 + rotr8(a1, 1); break;
    case 24: r = turn; break;
    case 25: r = a1 == 0 ? (a2 == 0 ? 128 : 1) : 0; break;
    case 26: r = a2 + rotr8(a1, 2); break;
    case 27: r = a2 ^ rotr8(a1, 1); break;
    case 28: return oFunc(uint8_t(~a1), b2, 24);
    case 29: r = a2 ^ rotr8(a1, 2); break;
    case 30: r = a2 + turn; break;
    case 31: r = a2 ^ rotl8(a1, 1); break;
    case 32: r = ((shl(a1, 8) | 170 | (a1 ^ 255)) >> 4) ^ a2; break;
    case 33: r = (((a1 ^ 255) | shl(a1, 8)) >> 3) ^ a2; break;
    case 34: r = (((shl(a1, 8) ^ 65280) | a1) >> 2) ^ a2; break;
    case 35: r = (((a1 ^ 92) | shl(a1, 8)) >> 5) ^ a2; break;
    case 36: r = ((shl(a1, 8) | 101 | (a1 ^ 60)) >> 2) ^ a2; break;
    case 37: r = (((a1 ^ 54) | shl(a1, 8)) >> 2) ^ a2; break;
    case 38: r = (((a1 ^ 54) | shl(a1, 8)) >> 4) ^ a2; break;
    case 39: r = (((a1 ^ 92) | shl(a1, 8) | 54) >> 1) ^ a2; break;
    case 40: r = (((a1 ^ 255) | shl(a1, 8)) >> 5) ^ a2; break;
    case 41: r = ((shl(~a1, 8) | a1) >> 6) ^ a2; break;
    case 42: r = (((a1 ^ 92) | shl(a1, 8)) >> 3) ^ a2; break;
    case 43: r = (((a1 ^ 60) | 101 | shl(a1, 8)) >> 5) ^ a2; break;
    case 44: r = (((a1 ^ 54) | shl(a1, 8)) >> 1) ^ a2; break;
    case 45: r = (((a1 ^ 101) | shl(a1, 8) | 60) >> 6) ^ a2; break;
    case 46: r = (((a1 ^ 92) | shl(a1, 8)) >> 2) ^ a2; break;
    case 47: r = (((a2 ^ 170) | shl(a2, 8) | 255) >> 3) ^ a1; break;
    case 48: r = (((a1 ^ 99) | shl(a1, 8) | 92) >> 6) ^ a2; break;
    case 49: r = (((a1 ^ 92) | shl(a1, 8) | 54) >> 7) ^ a2; break;
    case 50: r = (((a1 ^ 92) | shl(a1, 8)) >> 6) ^ a2; break;
    case 51: r = (((shl(a1, 8) ^ 65280) | a1) >> 3) ^ a2; break;
    case 52: r = (((a1 ^ 255) | shl(a1, 8)) >> 6) ^ a2; break;
    case 53: r = (((shl(a1, 8) ^ 65280) | a1) >> 5) ^ a2; break;
    case 54: r = (((a1 ^ 60) | 101 | shl(a1, 8)) >> 4) ^ a2; break;
    case 55: r = (((a1 ^ 99) | shl(a1, 8) | 92) >> 3) ^ a2; break;
    case 56: r = (((a1 ^ 99) | shl(a1, 8) | 92) >> 5) ^ a2; break;
    case 57: r = (((a1 ^ 175) | shl(a1, 8) | 250) >> 5) ^ a2; break;
    case 58: r = (((a1 ^ 92) | shl(a1, 8) | 54) >> 5) ^ a2; break;
    case 59: r = (((a1 ^ 92) | shl(a1, 8) | 54) >> 3) ^ a2; break;
    case 60: r = (((a1 ^ 54) | shl(a1, 8)) >> 3) ^ a2; break;
    case 61: r = (((a1 ^ 99) | shl(a1, 8) | 92) >> 4) ^ a2; break;
    case 62: r = (((a1 ^ 255) | shl(a1, 8) | 175) >> 6) ^ a2; break;
    case 63: r = (((a1 ^ 255) | shl(a1, 8)) >> 2) ^ a2; break;
    default: break;
  }
  return uint8_t(r);
}

std::array<uint8_t, 16> grind(uint32_t magicA, uint32_t magicB, std::array<uint8_t, 16> key, int version) {
  uint8_t used[64] = {}, order[64] = {};
  uint32_t num1 = magicA;
  const uint32_t num2 = magicB;
  std::array<int, 256> first{}, second{};
  for (int& v : first) v = uint8_t(magicA) >> 3, magicA = lcg(magicA);
  if (magicB == 0) magicB = 0x303F;
  for (int i = 0; i < 32; ++i) {
    uint32_t n;
    do {
      magicB = lcg(magicB);
      n = (magicB >> 2) & 0x1F;
    } while (used[n]);
    order[i] = uint8_t(n), used[n] = 1;
  }
  std::array<int, 256> table = first;
  magicA = num2;
  for (int& v : second) v = (uint8_t(magicA) >> 2) & 0x3F, magicA = lcg(magicA);
  if (version > 13) {
    for (int i = 32; i < 64; ++i) {
      uint32_t n;
      do {
        num1 = lcg(num1);
        n = ((num1 >> 2) & 0x1F) + 0x20;
      } while (used[n]);
      order[i] = uint8_t(n), used[n] = 1;
    }
    table = second;
  }
  for (int j = 0; j < 16; ++j) {
    uint8_t v = key[size_t(j)];
    for (int k = 0; k < 16; k += 2) v = oFunc(v, key[size_t(k + 1)], order[table[key[size_t(k)]]]);
    key[size_t(j)] = v;
  }
  return key;
}

// The song's key (as Xbox 360 games work it out; PlayStation 3 ones come to the same).
bool moggKey(const std::vector<uint8_t>& h, uint32_t entries, int version, uint8_t out[16]) {
  std::array<uint8_t, 16> hv;
  std::array<uint8_t, 32> hidden;
  const size_t base = 20 + size_t(entries) * 8 + 16;
  if (h.size() < base + 64) return false;
  {
    std::lock_guard lock(keysMutex);
    const auto found = moggKeys.hv.find(version == 13 ? 12 : version);
    if (found == moggKeys.hv.end() || !moggKeys.haveHidden) return false;
    hv = found->second;
    const uint64_t index = (uint64_t(le32(&h[base + 48])) | uint64_t(le32(&h[base + 52])) << 32) % 6 + 6;
    hidden = moggKeys.hidden[size_t(index)];
  }
  uint8_t mask[16];
  Aes128(hv.data()).decrypt(&h[base + 32], mask);
  for (int i = 0; i < 14; ++i) superShuffle(hidden);
  const auto mash = masher();
  for (size_t i = 0; i < 32; ++i) hidden[i] ^= mash[i];
  std::array<uint8_t, 16> bytes;
  for (size_t i = 0; i < 16; ++i) bytes[i] = uint8_t(hexDigit(hidden[i * 2 + 1]) + hexDigit(hidden[i * 2]) * 16);
  const auto ground = grind(le32(&h[base]), le32(&h[base + 8]), bytes, version);
  for (size_t i = 0; i < 16; ++i) out[i] = ground[i] ^ mask[i];
  return true;
}

// A song unlocked as it is read: AES-128 in counter mode, the counter (little-endian, added to the song's own start)
// counting 16-byte steps from the Ogg data; the head says the song is open (version 10).
class MoggSource : public BlockSource {
public:
  MoggSource(std::shared_ptr<Source> file, const uint8_t key[16], const uint8_t nonce[16], int64_t ogg, std::vector<uint8_t> head)
      : BlockSource(file->size(), 64 << 10, 8), file_(std::move(file)), aes_(key), ogg_(ogg), head_(std::move(head)) {
    std::memcpy(nonce_, nonce, 16);
  }

  // The first bytes of the Ogg data as they come out, to check the key and mend a disguised first page.
  void keystreamAt(int64_t chunk, uint8_t out[16]) const {
    uint8_t counter[16];
    unsigned carry = 0;
    uint64_t add = uint64_t(chunk);
    for (int i = 0; i < 16; ++i) {
      const unsigned sum = unsigned(nonce_[i]) + unsigned(add & 0xFF) + carry;
      counter[i] = uint8_t(sum);
      carry = sum >> 8;
      add >>= 8;
    }
    aes_.encrypt(counter, out);
  }

protected:
  bool load(int64_t number, uint8_t* out) override {
    const int64_t at = number * block_;
    const size_t length = size_t(std::min<int64_t>(block_, size_ - at));
    if (!file_->read(at, out, length)) return false;
    uint8_t stream[16];
    int64_t chunk = -1;
    for (size_t i = 0; i < length; ++i) {
      const int64_t p = at + int64_t(i);
      if (p < ogg_) continue;
      const int64_t c = (p - ogg_) >> 4;
      if (c != chunk) keystreamAt(chunk = c, stream);
      out[i] ^= stream[(p - ogg_) & 15];
    }
    // The head (version 10 now) and the mended first page.
    for (size_t i = 0; i < length; ++i) {
      const int64_t p = at + int64_t(i);
      if (p < int64_t(head_.size())) out[i] = head_[size_t(p)];
    }
    return true;
  }

private:
  std::shared_ptr<Source> file_;
  Aes128 aes_;
  uint8_t nonce_[16];
  int64_t ogg_;
  std::vector<uint8_t> head_;
};

bool hexBytes(const std::string& hex, uint8_t* out, size_t n) {
  if (hex.size() != n * 2) return false;
  for (size_t i = 0; i < n; ++i) {
    const int hi = hexDigit(uint8_t(hex[i * 2])), lo = hexDigit(uint8_t(hex[i * 2 + 1]));
    if (hi < 0 || hi > 15 || lo < 0 || lo > 15 || !std::isxdigit(static_cast<unsigned char>(hex[i * 2])) || !std::isxdigit(static_cast<unsigned char>(hex[i * 2 + 1]))) return false;
    out[i] = uint8_t(hi << 4 | lo);
  }
  return true;
}

} // namespace

void setHarmonixKeys(const std::string& text) {
  MoggKeys keys;
  int hiddenFound = 0;
  size_t at = 0;
  while (at < text.size()) {
    size_t end = text.find('\n', at);
    if (end == std::string::npos) end = text.size();
    std::string line = text.substr(at, end - at);
    at = end + 1;
    const size_t equals = line.find('=');
    if (equals == std::string::npos) continue;
    std::string name, hex;
    for (char ch : line.substr(0, equals)) if (!std::isspace(static_cast<unsigned char>(ch))) name += char(std::tolower(static_cast<unsigned char>(ch)));
    for (char ch : line.substr(equals + 1)) if (std::isxdigit(static_cast<unsigned char>(ch))) hex += ch;
    if (name == "ctr_key_0b") keys.have0b = hexBytes(hex, keys.ctr0b, 16);
    std::array<uint8_t, 16> k16;
    if (name == "hv_key_0c" && hexBytes(hex, k16.data(), 16)) keys.hv[12] = k16;
    if (name == "hv_key_0e" && hexBytes(hex, k16.data(), 16)) keys.hv[14] = k16;
    if (name == "hv_key_0f" && hexBytes(hex, k16.data(), 16)) keys.hv[15] = k16;
    if (name == "hv_key_10" && hexBytes(hex, k16.data(), 16)) keys.hv[16] = k16;
    int index = -1;
    if (name.size() == 13 && name.compare(0, 11, "hidden_key_") == 0 && std::isdigit(static_cast<unsigned char>(name[11])) && std::isdigit(static_cast<unsigned char>(name[12])))
      index = (name[11] - '0') * 10 + (name[12] - '0');
    if (index >= 0 && index < 12 && hexBytes(hex, keys.hidden[size_t(index)].data(), 32)) ++hiddenFound;
  }
  keys.haveHidden = hiddenFound == 12;
  std::lock_guard lock(keysMutex);
  moggKeys = std::move(keys);
}

bool harmonixKeysKnown() {
  std::lock_guard lock(keysMutex);
  return moggKeys.have0b || !moggKeys.hv.empty();
}

bool harmonixArchive(const std::vector<uint8_t>& hdr, const std::string& hdrPath, std::vector<HarmonixFile>& files) {
  std::vector<uint8_t> list = hdr;
  for (int attempt = 0; attempt < 3; ++attempt) {
    if (attempt) list = unscrambled(hdr.data(), hdr.size(), attempt == 1 ? 0 : 0xFF);
    std::vector<std::string> parts;
    std::vector<int64_t> sizes;
    std::vector<ArkFile> found;
    if (list.size() < 8 || !readArk(list, parts, sizes, found)) continue;
    // Parts not named in the list are the list's own name with _0, _1 … (in the same case).
    const size_t dot = hdrPath.rfind('.');
    const std::string stem = hdrPath.substr(0, dot);
    const bool upper = dot != std::string::npos && hdrPath.compare(dot, 4, ".HDR") == 0;
    std::vector<std::string> names(sizes.size());
    for (size_t i = 0; i < names.size(); ++i)
      names[i] = i < parts.size() && !parts[i].empty() ? parts[i] : stem + "_" + std::to_string(i) + (upper ? ".ARK" : ".ark");
    for (ArkFile& f : found) files.push_back({hdrPath + "/" + f.path, names[size_t(f.part)], f.offset, f.size});
    return !files.empty();
  }
  return false;
}

namespace {

// Rock Band's PlayStation 2 songs: a VGS file carried in an MPEG program stream (.pss) beside a video, in private
// stream 1 packets whose payload starts with the sub-stream 0xFF and three more bytes. The VGS is pieced together as it
// is read, never more of the stream looked through than the part asked for; its head says how long it is.
// (`sound` = the film's plain sound instead: its first audio stream, 0xC0, as CRI's Sofdec films, .sfd, carry an .adx.)
class PssSource : public Source {
public:
  explicit PssSource(std::shared_ptr<Source> base, bool sound = false) : base_(std::move(base)), sound_(sound) {}
  int64_t size() const override { return size_; }
  void setSize(int64_t size) { size_ = size; }
  bool read(int64_t offset, void* destination, size_t length) override {
    if (!liesIn(offset, length, size_)) return false;
    std::lock_guard<std::mutex> lock(mutex_);
    while (total_ < offset + int64_t(length)) if (!next()) return false;
    auto* out = static_cast<uint8_t*>(destination);
    size_t i = size_t(std::upper_bound(starts_.begin(), starts_.end(), offset) - starts_.begin()) - 1;
    while (length > 0 && i < pieces_.size()) {
      const Piece& p = pieces_[i];
      const int64_t within = offset - starts_[i];
      const size_t n = size_t(std::min<int64_t>(int64_t(length), p.length - within));
      if (!base_->read(p.at + within, out, n)) return false;
      out += n, offset += int64_t(n), length -= n, ++i;
    }
    return length == 0;
  }

private:
  struct Piece { int64_t at, length; };
  // The next packet of the VGS added; false at the end of the stream.
  bool next() {
    const int64_t end = base_->size();
    uint8_t h[16];
    int lost = 0;
    while (scan_ + 16 <= end) {
      if (!base_->read(scan_, h, sizeof h)) return false;
      if (h[0] != 0 || h[1] != 0 || h[2] != 1) {  // (out of step: on to the next start code)
        if (++lost > 4096) return false;
        ++scan_;
        continue;
      }
      const uint8_t id = h[3];
      if (id == 0xB9) return false;                                                       // the end
      if (id == 0xBA) { scan_ += (h[4] & 0xF0) == 0x20 ? 12 : 14 + (h[13] & 7); continue; }  // a pack's head
      if (id < 0xBB) { ++scan_; continue; }
      const int64_t packet = scan_ + 6 + (h[4] << 8 | h[5]);
      if (sound_) {
        // The head of an MPEG-1 packet: filling, the size of a buffer, one or two times.
        uint8_t p[40];
        size_t at = 0;
        const bool ours = id == 0xC0 && packet > scan_ + 46 && packet <= end && base_->read(scan_ + 6, p, sizeof p);
        const int64_t from = scan_ + 6;
        scan_ = packet;
        if (!ours) continue;
        if ((p[0] & 0xC0) == 0x80) {  // (MPEG-2's says how long it is)
          at = size_t(3 + p[2]);
        } else {
          while (at < 17 && p[at] == 0xFF) ++at;
          if ((p[at] & 0xC0) == 0x40) at += 2;
          at += (p[at] & 0xF0) == 0x20 ? 5 : (p[at] & 0xF0) == 0x30 ? 10 : 1;
        }
        if (from + int64_t(at) >= packet) continue;
        starts_.push_back(total_);
        pieces_.push_back({from + int64_t(at), packet - from - int64_t(at)});
        total_ += packet - from - int64_t(at);
        return true;
      }
      const int64_t payload = scan_ + 9 + h[8];
      uint8_t sub = 0;
      const bool ours = id == 0xBD && payload + 4 < packet && packet <= end && base_->read(payload, &sub, 1) && sub == 0xFF;
      scan_ = packet;
      if (ours) {
        starts_.push_back(total_);
        pieces_.push_back({payload + 4, packet - payload - 4});
        total_ += packet - payload - 4;
        return true;
      }
    }
    return false;
  }
  std::shared_ptr<Source> base_;
  bool sound_ = false;
  int64_t size_ = INT64_MAX, scan_ = 0, total_ = 0;
  std::vector<int64_t> starts_;
  std::vector<Piece> pieces_;
  std::mutex mutex_;
};

}  // namespace

std::shared_ptr<Source> openPss(const std::shared_ptr<Source>& file) {
  if (!file || file->size() < 0x1000) return nullptr;
  auto pss = std::make_shared<PssSource>(file);
  uint8_t h[0x80];
  if (!pss->read(0, h, sizeof h) || std::memcmp(h, "VgS!", 4) != 0) return nullptr;
  // Its length: the head, then each stream's frames of 16 bytes (at most 15 streams).
  int64_t size = 0x80;
  for (int i = 0; i < 15; ++i) {
    const uint32_t rate = le32(h + 8 + 8 * i), frames = le32(h + 12 + 8 * i);
    if (rate == 0) break;
    size += int64_t(frames) * 16;
  }
  pss->setSize(size);
  return pss;
}

std::shared_ptr<Source> openFilm(const std::shared_ptr<Source>& file) {
  if (!file || file->size() < 0x4000) return nullptr;
  uint8_t h[20];
  if (!file->read(0, h, 4) || h[0] || h[1] || h[2] != 1 || h[3] != 0xBA) return nullptr;
  auto film = std::make_shared<PssSource>(file, true);
  // CRI's ADX: where its sound begins, blocks of 18 bytes for 32 samples a channel, how many samples.
  if (!film->read(0, h, sizeof h) || be16(h) != 0x8000 || h[4] < 2 || h[4] > 4 || h[5] != 18 || h[6] != 4 || h[7] < 1 || h[7] > 8 || !be32(h + 12)) return nullptr;
  film->setSize(std::min(file->size(), int64_t(be16(h + 2)) + 4 + (int64_t(be32(h + 12)) + 31) / 32 * 18 * h[7]));
  return film;
}

std::shared_ptr<Source> openMogg(const std::shared_ptr<Source>& file) {
  if (!file || file->size() < 64) return file;
  uint8_t head[20];
  if (!file->read(0, head, sizeof head)) return nullptr;
  const uint32_t version = le32(head), ogg = le32(head + 4), entries = le32(head + 16);
  if (version == 10) return file;
  if (version < 11 || version > 16 || ogg < 20 || ogg > (1 << 20) || ogg >= file->size() || entries > 100000) return nullptr;
  const size_t nonceAt = 20 + size_t(entries) * 8;
  std::vector<uint8_t> h(size_t(ogg) + 64);
  if (int64_t(h.size()) > file->size() || nonceAt + 16 + 64 > h.size() || !file->read(0, h.data(), h.size())) return nullptr;
  uint8_t key[16];
  if (version == 11) {
    std::lock_guard lock(keysMutex);
    if (!moggKeys.have0b) return nullptr;
    std::memcpy(key, moggKeys.ctr0b, 16);
  } else if (!moggKey(h, entries, int(version), key)) {
    return nullptr;
  }
  auto mogg = std::make_shared<MoggSource>(file, key, &h[nonceAt], int64_t(ogg), std::vector<uint8_t>());
  // The first 64 bytes of the Ogg data: "OggS" when the key is right ("HMXA": a first page in disguise).
  uint8_t first[64];
  for (int c = 0; c < 4; ++c) {
    uint8_t stream[16];
    mogg->keystreamAt(c, stream);
    for (int i = 0; i < 16; ++i) first[c * 16 + i] = h[ogg + size_t(c * 16 + i)] ^ stream[i];
  }
  if (std::memcmp(first, "HMXA", 4) == 0) {
    const uint32_t a = le32(&h[nonceAt + 16]), b = le32(&h[nonceAt + 24]);
    const uint32_t hashA = lcg(lcg(a ^ 0x5C5C5C5Cu)), hashB = lcg(b ^ 0x36363636u);
    std::memcpy(first, "OggS", 4);
    for (int i = 0; i < 4; ++i) first[12 + i] ^= uint8_t(hashA >> (24 - 8 * i)), first[20 + i] ^= uint8_t(hashB >> (24 - 8 * i));
  }
  if (std::memcmp(first, "OggS", 4) != 0) return nullptr;
  std::vector<uint8_t> mended(h.begin(), h.begin() + ogg);
  mended[0] = 10, mended[1] = mended[2] = mended[3] = 0;
  mended.insert(mended.end(), first, first + 64);
  return std::make_shared<MoggSource>(file, key, &h[nonceAt], int64_t(ogg), std::move(mended));
}

// A song file's name as the song list knows it: "x.mogg", "x.vgs" and "x.pss.vgs" (a PS2 video stream's song) are "x".
static std::string songFile(const std::string& path) {
  std::string file = lowerCase(path.substr(path.rfind('/') + 1));
  if (hasSuffix(file, ".pss.vgs")) file.resize(file.size() - 4);
  return file.substr(0, file.rfind('.'));
}

bool harmonixSong(Container& container, const std::string& path, std::string& name, std::string& artist) {
  const std::string file = songFile(path);
  const auto& songs = songsOf(container);
  const auto found = songs.find(file);
  if (found == songs.end() || found->second.name.empty()) return false;
  name = found->second.name, artist = found->second.artist;
  return true;
}

bool harmonixMix(Container& container, const std::string& path, int channels, std::vector<float>& left, std::vector<float>& right) {
  if (channels <= 2) return false;
  left.assign(size_t(channels), 0.f), right.assign(size_t(channels), 0.f);
  const std::string low = lowerCase(path);
  const bool mogg = hasSuffix(low, ".mogg") || hasSuffix(low, ".pss.vgs");  // (the song list's mix is for these)
  const std::string file = songFile(path);
  static const std::map<std::string, Song> none;
  const auto& songs = mogg ? songsOf(container) : none;
  const auto found = mogg ? songs.find(file) : songs.end();
  if (found != songs.end() && found->second.pans.size() == size_t(channels)) {
    const Song& s = found->second;
    for (int c = 0; c < channels; ++c) {
      if (std::find(s.crowd.begin(), s.crowd.end(), c) != s.crowd.end()) continue;
      const double gain = std::pow(10.0, (size_t(c) < s.vols.size() ? s.vols[size_t(c)] : 0.0) / 20.0), pan = std::clamp(s.pans[size_t(c)], -1.0, 1.0);
      left[size_t(c)] = float(gain * (pan <= 0 ? 1.0 : 1.0 - pan));
      right[size_t(c)] = float(gain * (pan >= 0 ? 1.0 : 1.0 + pan));
    }
  } else if (channels % 2 == 0) {
    // Stereo pairs, one an instrument (Guitar Hero's .vgs, menu songs): left with left, right with right.
    for (int c = 0; c < channels; ++c) (c % 2 ? right : left)[size_t(c)] = 1.f;
  } else {
    for (int c = 0; c < channels; ++c) left[size_t(c)] = right[size_t(c)] = 0.7f;
  }
  // Room for the parts to add up: the app's level brings it back. The PlayStation 2's parts are each mastered louder.
  const float room = hasSuffix(low, ".vgs") ? 0.3f : 0.6f;
  for (int c = 0; c < channels; ++c) left[size_t(c)] *= room, right[size_t(c)] *= room;
  return true;
}

} // namespace gamemusic
