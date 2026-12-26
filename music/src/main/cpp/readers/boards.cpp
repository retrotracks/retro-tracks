// How SNK's later cartridges scramble their sound programs and samples is as MAME describes it (prot_cmc.cpp, prot_pcm2.cpp;
// BSD-3-Clause, S. Smith, David Haywood, Fabio Priuli).
#include "boards.h"

#include "../chips/board.h"

#include <algorithm>
#include <cstring>
#include <map>

namespace gamemusic {

namespace {

class Bytes : public Source {
public:
  explicit Bytes(std::vector<uint8_t> b) : bytes_(std::move(b)) {}
  int64_t size() const override { return int64_t(bytes_.size()); }
  bool read(int64_t offset, void* to, size_t length) override {
    if (!liesIn(offset, length, size())) return false;
    std::memcpy(to, bytes_.data() + offset, length);
    return true;
  }

private:
  std::vector<uint8_t> bytes_;
};

const uint8_t kHigh[256] = {
    0x0a, 0x72, 0xb7, 0xaf, 0x67, 0xde, 0x1d, 0xb1, 0x78, 0xc4, 0x4f, 0xb5, 0x4b, 0x18, 0x76, 0xdd,
    0x11, 0xe2, 0x36, 0xa1, 0x82, 0x03, 0x98, 0xa0, 0x10, 0x5f, 0x3f, 0xd6, 0x1f, 0x90, 0x6a, 0x0b,
    0x70, 0xe0, 0x64, 0xcb, 0x9f, 0x38, 0x8b, 0x53, 0x04, 0xca, 0xf8, 0xd0, 0x07, 0x68, 0x56, 0x32,
    0xae, 0x1c, 0x2e, 0x48, 0x63, 0x92, 0x9a, 0x9c, 0x44, 0x85, 0x41, 0x40, 0x09, 0xc0, 0xc8, 0xbf,
    0xea, 0xbb, 0xf7, 0x2d, 0x99, 0x21, 0xf6, 0xba, 0x15, 0xce, 0xab, 0xb0, 0x2a, 0x60, 0xbc, 0xf1,
    0xf0, 0x9e, 0xd5, 0x97, 0xd8, 0x4e, 0x14, 0x9d, 0x42, 0x4d, 0x2c, 0x5c, 0x2b, 0xa6, 0xe1, 0xa7,
    0xef, 0x25, 0x33, 0x7a, 0xeb, 0xe7, 0x1b, 0x6d, 0x4c, 0x52, 0x26, 0x62, 0xb6, 0x35, 0xbe, 0x80,
    0x01, 0xbd, 0xfd, 0x37, 0xf9, 0x47, 0x55, 0x71, 0xb4, 0xf2, 0xff, 0x27, 0xfa, 0x23, 0xc9, 0x83,
    0x17, 0x39, 0x13, 0x0d, 0xc7, 0x86, 0x16, 0xec, 0x49, 0x6f, 0xfe, 0x34, 0x05, 0x8f, 0x00, 0xe6,
    0xa4, 0xda, 0x7b, 0xc1, 0xf3, 0xf4, 0xd9, 0x75, 0x28, 0x66, 0x87, 0xa8, 0x45, 0x6c, 0x20, 0xe9,
    0x77, 0x93, 0x7e, 0x3c, 0x1e, 0x74, 0xf5, 0x8c, 0x3e, 0x94, 0xd4, 0xc2, 0x5a, 0x06, 0x0e, 0xe8,
    0x3d, 0xa9, 0xb2, 0xe3, 0xe4, 0x22, 0xcf, 0x24, 0x8e, 0x6b, 0x8a, 0x8d, 0x84, 0x4a, 0xd2, 0x91,
    0x88, 0x79, 0x57, 0xa5, 0x0f, 0xcd, 0xb9, 0xac, 0x3b, 0xaa, 0xb3, 0xd1, 0xee, 0x31, 0x81, 0x7c,
    0xd7, 0x89, 0xd3, 0x96, 0x43, 0xc5, 0xc6, 0xc3, 0x69, 0x7f, 0x46, 0xdf, 0x30, 0x5b, 0x6e, 0xe5,
    0x08, 0x95, 0x9b, 0xfb, 0xb8, 0x58, 0x0c, 0x61, 0x50, 0x5d, 0x3a, 0xa2, 0x29, 0x12, 0xfc, 0x51,
    0x7d, 0x1a, 0x02, 0x65, 0x54, 0x5e, 0x19, 0xcc, 0xdc, 0xdb, 0x73, 0xed, 0xad, 0x59, 0x2f, 0xa3};
const uint8_t kLow[256] = {
    0xf4, 0xbc, 0x02, 0xf7, 0x2c, 0x3d, 0xe8, 0xd9, 0x50, 0x62, 0xec, 0xbd, 0x53, 0x73, 0x79, 0x61,
    0x00, 0x34, 0xcf, 0xa2, 0x63, 0x28, 0x90, 0xaf, 0x44, 0x3b, 0xc5, 0x8d, 0x3a, 0x46, 0x07, 0x70,
    0x66, 0xbe, 0xd8, 0x8b, 0xe9, 0xa0, 0x4b, 0x98, 0xdc, 0xdf, 0xe2, 0x16, 0x74, 0xf1, 0x37, 0xf5,
    0xb7, 0x21, 0x81, 0x01, 0x1c, 0x1b, 0x94, 0x36, 0x09, 0xa1, 0x4a, 0x91, 0x30, 0x92, 0x9b, 0x9a,
    0x29, 0xb1, 0x38, 0x4d, 0x55, 0xf2, 0x56, 0x18, 0x24, 0x47, 0x9d, 0x3f, 0x80, 0x1f, 0x22, 0xa4,
    0x11, 0x54, 0x84, 0x0d, 0x25, 0x48, 0xee, 0xc6, 0x59, 0x15, 0x03, 0x7a, 0xfd, 0x6c, 0xc3, 0x33,
    0x5b, 0xc4, 0x7b, 0x5a, 0x05, 0x7f, 0xa6, 0x40, 0xa9, 0x5d, 0x41, 0x8a, 0x96, 0x52, 0xd3, 0xf0,
    0xab, 0x72, 0x10, 0x88, 0x6f, 0x95, 0x7c, 0xa8, 0xcd, 0x9c, 0x5f, 0x32, 0xae, 0x85, 0x39, 0xac,
    0xe5, 0xd7, 0xfb, 0xd4, 0x08, 0x23, 0x19, 0x65, 0x6b, 0xa7, 0x93, 0xbb, 0x2b, 0xbf, 0xb8, 0x35,
    0xd0, 0x06, 0x26, 0x68, 0x3e, 0xdd, 0xb9, 0x69, 0x2a, 0xb2, 0xde, 0x87, 0x45, 0x58, 0xff, 0x3c,
    0x9e, 0x7d, 0xda, 0xed, 0x49, 0x8c, 0x14, 0x8e, 0x75, 0x2f, 0xe0, 0x6e, 0x78, 0x6d, 0x20, 0xd2,
    0xfa, 0x2d, 0x51, 0xcc, 0xc7, 0xe7, 0x1d, 0x27, 0x97, 0xfc, 0x31, 0xdb, 0xf8, 0x42, 0xe3, 0x99,
    0x5e, 0x83, 0x0e, 0xb4, 0x2e, 0xf6, 0xc0, 0x0c, 0x4c, 0x57, 0xb6, 0x64, 0x0a, 0x17, 0xa3, 0xc1,
    0x77, 0x12, 0xfe, 0xe6, 0x8f, 0x13, 0x71, 0xe4, 0xf9, 0xad, 0x9f, 0xce, 0xd5, 0x89, 0x7e, 0x0f,
    0xc2, 0x86, 0xf3, 0x67, 0xba, 0x60, 0x43, 0xc9, 0x04, 0xb3, 0xb0, 0x1e, 0xb5, 0xc8, 0xeb, 0xa5,
    0x76, 0xea, 0x5c, 0x82, 0x1a, 0x4f, 0xaa, 0xca, 0xe1, 0x0b, 0x4e, 0xcb, 0x6a, 0xef, 0xd1, 0xd6};

template <size_t N> uint32_t bits(uint32_t v, const uint8_t (&order)[N]) {  // the highest first
  uint32_t out = 0;
  for (size_t i = 0; i < N; ++i) out = out << 1 | (v >> order[i] & 1);
  return out;
}

// The sound program of a cartridge with SNK's chip CMC50.
std::vector<uint8_t> unscrambled(const std::vector<uint8_t>& rom) {
  static const uint8_t block[8][16] = {
      {4, 5, 9, 6, 13, 11, 12, 0, 8, 3, 2, 1, 7, 10, 14, 15}, {12, 6, 0, 10, 14, 4, 13, 5, 3, 2, 9, 15, 11, 8, 1, 7},
      {9, 12, 11, 13, 5, 2, 0, 4, 1, 15, 7, 10, 3, 14, 6, 8},  {5, 14, 12, 1, 10, 0, 6, 13, 7, 11, 4, 3, 9, 15, 8, 2},
      {11, 0, 2, 5, 12, 7, 4, 9, 10, 8, 3, 14, 15, 6, 13, 1},  {13, 10, 5, 8, 1, 12, 14, 6, 2, 9, 0, 7, 4, 3, 15, 11},
      {2, 4, 7, 12, 0, 3, 9, 11, 14, 1, 15, 6, 8, 13, 5, 10},  {6, 1, 13, 15, 8, 5, 10, 14, 11, 4, 12, 2, 0, 7, 3, 9}};
  static const uint8_t keyed[16] = {12, 0, 2, 4, 8, 15, 7, 13, 10, 1, 3, 6, 11, 9, 14, 5}, last[16] = {7, 15, 14, 6, 5, 13, 12, 4, 11, 3, 10, 2, 9, 1, 8, 0};
  std::vector<uint8_t> all = rom, out(0x80000);
  all.resize(0x80000);
  uint16_t key = 0;
  for (size_t i = 0; i < 0x10000; ++i) key = uint16_t(key + all[i]);
  const uint32_t mask = bits(key, keyed);
  for (uint32_t i = 0; i < out.size(); ++i) {
    const uint32_t part = i >> 16 & 7;
    uint32_t a = bits((i & 0xFFFF) ^ mask, block[part]);
    a ^= kLow[a >> 8 & 0xFF];
    a ^= uint32_t(kHigh[a & 0xFF]) << 8;
    out[i] = all[part << 16 | bits(a, last)];
  }
  // (What lies behind the end of a smaller one is nothing.)
  while (out.size() > 0x10000 && std::all_of(out.end() - 0x10000, out.end(), [&](uint8_t v) { return v == *(out.end() - 1); })) out.resize(out.size() - 0x10000);
  return out;
}

// Does a sound program begin here? They switch the interrupts off and set their stack first.
bool program(const std::vector<uint8_t>& b) {
  if (b.size() < 0x1000) return false;
  size_t at = 0;
  for (int i = 0; i < 4 && at < 0x1000; ++i) {
    const uint8_t v = b[at];
    if (v == 0xF3) return true;                                       // DI
    if (v == 0x31) return b[at + 2] >= 0xF8;                          // LD SP
    if (v == 0xED && (b[at + 1] == 0x56 || b[at + 1] == 0x5E)) return true;  // IM 1, IM 2
    if (v == 0xC3) at = size_t(b[at + 1] | b[at + 2] << 8);           // JP
    else if (v == 0x18) at = size_t(int(at) + 2 + int8_t(b[at + 1]));  // JR
    else if (v == 0x00) ++at, --i;
    else return false;
    if (i < -64) return false;
  }
  return false;
}

// Samples scrambled by SNK's chip PCM2, by the cartridge's number.
void samplesOf(int number, std::vector<uint8_t>& rom) {
  if (const int step = number == 263 ? 8 : number == 264 ? 16 : number == 267 ? 4 : 0) {
    std::vector<uint8_t> was(rom.begin(), rom.begin() + std::min<long>(step, long(rom.size())));
    for (size_t i = 0; i + size_t(step) <= rom.size(); i += size_t(step)) {
      std::memcpy(was.data(), rom.data() + i, size_t(step));
      for (size_t j = 0; j < size_t(step); ++j) rom[i + j] = was[j ^ size_t(step / 2)];
    }
    return;
  }
  static const std::map<int, int> which = {{265, 0}, {266, 1}, {268, 2}, {269, 3}, {270, 4}, {271, 5}, {272, 6}};
  static const uint32_t places[7][2] = {{0x000000, 0xA5000}, {0xFFCE20, 0x01000}, {0xFE2CF6, 0x4E001}, {0xFFAC28, 0xC2000}, {0xFEB2C0, 0x0A000}, {0xFF14EA, 0xA7001}, {0xFFB440, 0x02000}};
  static const uint8_t over[7][8] = {{0xF9, 0xE0, 0x5D, 0xF3, 0xEA, 0x92, 0xBE, 0xEF}, {0xC4, 0x83, 0xA8, 0x5F, 0x21, 0x27, 0x64, 0xAF}, {0xC3, 0xFD, 0x81, 0xAC, 0x6D, 0xE7, 0xBF, 0x9E}, {0xC3, 0xFD, 0x81, 0xAC, 0x6D, 0xE7, 0xBF, 0x9E},
                                     {0xCB, 0x29, 0x7D, 0x43, 0xD2, 0x3A, 0xC2, 0xB4}, {0x4B, 0xA4, 0x63, 0x46, 0xF0, 0x91, 0xEA, 0x62}, {0x4B, 0xA4, 0x63, 0x46, 0xF0, 0x91, 0xEA, 0x62}};
  const auto w = which.find(number);
  if (w == which.end()) return;
  std::vector<uint8_t> was = rom;
  was.resize(0x1000000);
  for (size_t i = was.size(); rom.size() < was.size() && i > rom.size(); --i) was[i - 1] = was[(i - 1) % rom.size()];
  rom.resize(0x1000000);
  for (uint32_t i = 0; i < rom.size(); ++i) {
    uint32_t j = (i & 0xFE0000) | (i & 1) << 16 | (i & 0xFFFE) | (i >> 16 & 1);
    j ^= places[w->second][1];
    rom[j] = was[(i + places[w->second][0]) & 0xFFFFFF] ^ over[w->second][j & 7];
  }
}

std::unique_ptr<Container> container(const char* name, const char* file, std::vector<uint8_t> image) {
  const int64_t size = int64_t(image.size());
  return std::make_unique<ListedContainer>(name, std::make_shared<Bytes>(std::move(image)), std::vector<Entry>{{file, 0, size}});
}

} // namespace

// --- Other boards ---

struct BoardPiece { uint32_t crc, from, to, size; };
struct BoardSet { uint32_t layout; uint8_t decode; uint32_t first, count; };
#include "board_sets.inc"

int bit(uint32_t v, int n) { return int(v >> n & 1); }

// Capcom's Kabuki, a Z80 that reads its program scrambled, instructions another way than numbers (after MAME's kabuki.cpp:
// Paul Leaman, Mike Harris, Nicola Salmoria and others).
uint8_t kabuki(uint8_t v, uint32_t swap1, uint32_t swap2, uint8_t over, uint32_t select) {
  auto swapped = [](uint8_t b, uint32_t key, uint32_t sel, bool back) {
    for (int i = 0; i < 4; ++i) if (sel & (1u << (key >> (back ? 12 - 4 * i : 4 * i) & 7))) b = uint8_t((b & ~(3 << 2 * i)) | (b >> (2 * i + 1) & 1) << 2 * i | (b >> 2 * i & 1) << (2 * i + 1));
    return b;
  };
  auto turned = [](uint8_t b) { return uint8_t(b << 1 | b >> 7); };
  v = turned(swapped(v, swap1 & 0xFFFF, select & 0xFF, false));
  v = turned(uint8_t(swapped(v, swap1 >> 16, select & 0xFF, true) ^ over));
  v = turned(swapped(v, swap2 & 0xFFFF, select >> 8, true));
  return swapped(v, swap2 >> 16, select >> 8, false);
}
// Seibu's SEI80BU (after MAME's sei80bu.cpp: Olivier Galibert and others).
uint8_t sei80bu(uint8_t v, uint32_t a, bool instruction) {
  auto b = [&](int n) { return bit(a, n) != 0; };
  auto change = [&](int i, int j) { if (bit(v, i) != bit(v, j)) v = uint8_t(v ^ (1 << i) ^ (1 << j)); };
  if (b(9) && b(8)) v ^= 0x80;
  if (b(11) && b(4) && b(1)) v ^= 0x40;
  if (instruction && !b(13) && b(12)) v ^= 0x20;
  if (instruction && !b(6) && b(1)) v ^= 0x10;
  if (instruction && !b(12) && b(2)) v ^= 0x08;
  if (b(11) && !b(8) && b(1)) v ^= 0x04;
  if (b(13) && !b(6) && b(4)) v ^= 0x02;
  if (!b(11) && b(9) && b(2)) v ^= 0x01;
  if (b(13) && b(4)) change(0, 1);
  if (b(8) && b(4)) change(2, 3);
  if (instruction && b(12) && b(9)) change(4, 5);
  if (instruction && b(11) && !b(6)) change(6, 7);
  return v;
}
// The program as numbers, and as instructions.
std::vector<uint8_t> decoded(int how, std::vector<uint8_t>& code) {
  static const struct { uint32_t one, two; uint16_t add; uint8_t over; } keys[4] = {{0x01234567, 0x54163072, 0x5151, 0x51}, {0x76543210, 0x24601357, 0x4343, 0x43}, {0x67452103, 0x75316024, 0x2222, 0x22}, {0x54321076, 0x65432107, 0x3131, 0x19}};
  std::vector<uint8_t> instructions(code.begin(), code.begin() + std::min<long>(long(code.size()), how == 6 ? 0x2000 : 0x8000));
  if (how == 5) for (size_t a = 0x10000; a < code.size(); ++a) code[a] = sei80bu(code[a], uint32_t(0x8000 | (a & 0x7FFF)), false);
  for (uint32_t a = 0; a < instructions.size() && how; ++a) {
    const uint8_t v = code[a];
    if (how >= 5) {
      instructions[a] = sei80bu(v, a, true), code[a] = sei80bu(v, a, false);
    } else {
      const auto& k = keys[how - 1];
      instructions[a] = kabuki(v, k.one, k.two, k.over, a + k.add), code[a] = kabuki(v, k.one, k.two, k.over, (a ^ 0x1FC0) + k.add + 1);
    }
  }
  return instructions;
}

// A set is known by its files' checksums: those of its sound program all have to be there.
std::unique_ptr<Container> openArcade(const std::shared_ptr<Source>& image, const std::vector<ZipEntry>& entries, const std::string& path) {
  static const std::multimap<uint32_t, uint32_t> programs = [] {
    std::multimap<uint32_t, uint32_t> m;
    uint32_t i = 0;
    for (const BoardSet& s : kSets) m.emplace(kPieces[s.first].crc, i++);
    return m;
  }();
  std::map<uint32_t, const ZipEntry*> files;
  for (const ZipEntry& e : entries) if (e.size > 0 && e.size <= (32 << 20)) files.emplace(e.crc, &e);
  const BoardSet* best = nullptr;
  double most = 0;
  for (const auto& [crc, e] : files) {
    for (auto [i, end] = programs.equal_range(crc); i != end; ++i) {
      const BoardSet& s = kSets[i->second];
      uint32_t there = 0;
      bool whole = true;
      for (uint32_t k = 0; k < s.count; ++k) {
        const BoardPiece& p = kPieces[s.first + k];
        const bool has = files.count(p.crc) != 0;
        there += has, whole = whole && (has || p.to >> 28);
      }
      // (The one of which most is there, then the bigger one.)
      const double rank = double(there) / s.count + there / 1e6;
      if (whole && rank > most) best = &s, most = rank;
    }
  }
  if (!best) return nullptr;
  std::vector<std::vector<uint8_t>> parts(8);
  std::map<uint32_t, std::vector<uint8_t>> read;
  for (uint32_t k = 0; k < best->count; ++k) {
    const BoardPiece& p = kPieces[best->first + k];
    const auto f = files.find(p.crc);
    if (f == files.end()) continue;
    std::vector<uint8_t>& file = read[p.crc];
    if (file.empty()) {
      auto source = openZipEntry(image, *f->second, path);
      file.resize(size_t(f->second->size));
      if (!source || !source->read(0, file.data(), file.size())) return nullptr;
    }
    std::vector<uint8_t>& part = parts[p.to >> 28];
    const uint32_t to = p.to & 0xFFFFFFF, how = p.size >> 28, size = uint32_t(std::min<size_t>(p.size & 0xFFFFFFF, file.size() > p.from ? file.size() - p.from : 0)), step = how == 2 ? 2 : how == 4 ? 4 : 1;
    const size_t end = size_t(to) + size_t(size) * step;
    if (!size || end > (64u << 20)) continue;
    if (part.size() < end) part.resize(end, 0xFF);
    for (uint32_t i = 0; i < size; ++i) part[how == 1 ? (to + i) ^ 1 : to + size_t(i) * step] = file[p.from + i];
  }
  if (best->decode) parts[7] = decoded(best->decode, parts[0]);
  return container("Arcade", "arcade.brd", boardImage(BoardKind(best->layout), parts));
}

std::unique_ptr<Container> openBoard(const std::shared_ptr<Source>& image, const std::vector<ZipEntry>& entries, const std::string& path) {
  if (entries.empty() || entries.size() > 400) return nullptr;
  if (auto board = openArcade(image, entries, path)) return board;
  // Neo Geo: its files are numbered by what they are: 201-m1.m1 (the sound program), 201-v1.v1 (samples), 201-c1.c1 (pictures).
  // (In older sets v11, v12 are the samples of the six voices, v21, v22 those of the seventh.)
  std::map<std::string, const ZipEntry*> first, second;
  const ZipEntry* sound = nullptr;
  size_t pictures = 0;
  auto numbered = [](const std::string& k, char letter, size_t digits) { return k.size() == 1 + digits && k[0] == letter && std::all_of(k.begin() + 1, k.end(), [](char c) { return c >= '0' && c <= '9'; }); };
  // ("201-m1.m1", or "272-m1d.bin".)
  auto kind = [&](const ZipEntry& e) {
    std::string name = e.name.substr(e.name.find_last_of('/') + 1);
    for (char& c : name) c = char(std::tolower(static_cast<unsigned char>(c)));
    const size_t dot = name.find_last_of('.');
    if (dot == std::string::npos) return std::string();
    std::string k = name.substr(dot + 1), stem = name.substr(0, dot);
    if (k != "bin" && k != "rom") return k;
    stem = stem.substr(stem.find_last_of("-_") + 1);
    while (stem.size() > 2 && std::isalpha(static_cast<unsigned char>(stem.back()))) stem.pop_back();
    return numbered(stem, 'm', 1) || numbered(stem, 'v', 1) || numbered(stem, 'v', 2) || numbered(stem, 'c', 1) || numbered(stem, 'c', 2) ? stem : k;
  };
  for (const ZipEntry& e : entries) {
    const std::string k = kind(e);
    if (e.size <= 0 || e.size > (32 << 20)) continue;
    if (numbered(k, 'm', 1) && (!sound || k == "m1")) sound = &e;
    if (numbered(k, 'v', 1) || (numbered(k, 'v', 2) && k[1] == '1')) first[k] = &e;
    if (numbered(k, 'v', 2) && k[1] == '2') second[k] = &e;
    pictures += numbered(k, 'c', 1) || numbered(k, 'c', 2);
  }
  if (sound && pictures >= 2 && sound->size <= (1 << 20)) {
    auto whole = [&](const std::map<std::string, const ZipEntry*>& files) {
      std::vector<uint8_t> all;
      for (const auto& [name, e] : files) {
        auto source = openZipEntry(image, *e, path);
        const size_t at = all.size();
        all.resize(at + size_t(e->size));
        if (!source || !source->read(0, all.data() + at, size_t(e->size))) return std::vector<uint8_t>();
      }
      return all;
    };
    std::vector<uint8_t> code = whole({{"m1", sound}});
    int number = std::atoi(sound->name.c_str() + sound->name.find_last_of('/') + 1);
    if (!program(code)) {
      std::vector<uint8_t> plain = unscrambled(code);
      if (!program(plain)) return nullptr;
      code = std::move(plain);
    } else if (number != 264 && number != 267 && number != 272 && number != 268) {
      number = 0;  // (nothing is scrambled)
    }
    std::vector<uint8_t> samples = whole(first), others = whole(second);
    if (number && !samples.empty()) samplesOf(number, samples);
    std::vector<std::vector<uint8_t>> parts;
    parts.push_back(std::move(code)), parts.push_back(std::move(samples)), parts.push_back(std::move(others));
    return container("Neo Geo", "neogeo.brd", boardImage(BoardKind::Neo, parts));
  }
  return nullptr;
}

const char* boardCodec(const std::string& file) { return file.find("neogeo") != std::string::npos ? "Neo Geo sequence" : "Arcade sequence"; }

} // namespace gamemusic
