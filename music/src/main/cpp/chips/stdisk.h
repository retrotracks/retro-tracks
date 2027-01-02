// An Atari ST's disks as the drive's head sees them: for every track the cells of one turn. From the Software Preservation
// Society's copies (.ipf: every track in pieces, marks and gaps included), and from plain copies of the sectors (.st, .msa),
// whose tracks are laid out as the ST's own formatting program does it.
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>

namespace gamemusic {
namespace {

struct StTrack {
  std::vector<uint8_t> cells;                          // eight in a byte, the first one highest
  uint32_t many = 0;                                   // cells in a turn; 0 = nothing was ever written there
  std::vector<std::pair<uint32_t, uint32_t>> loose;    // from, to: read differently every time
  struct Pace { uint32_t from, to; double by; };       // written slower or faster than the rest: how long its cells are
  std::vector<Pace> paces;
  bool at(uint32_t i) const { return cells[i >> 3] >> (7 - (i & 7)) & 1; }
};
struct StDisk {
  StTrack track[2][86];
  bool any = false;
};

// Cells put one behind another. A bit of data is two cells: one for the clock, set between two zeros only, and its own.
class StCells {
public:
  std::vector<uint8_t> out;
  uint32_t many = 0;
  void cell(bool v) {
    if (!(many & 7)) out.push_back(0);
    if (v) out.back() = uint8_t(out.back() | 0x80 >> (many & 7));
    ++many, last_ = v;
  }
  void raw(const uint8_t* p, size_t bits) { for (size_t i = 0; i < bits; ++i) cell(p[i >> 3] >> (7 - (i & 7)) & 1); }
  void data(const uint8_t* p, size_t bits) {
    for (size_t i = 0; i < bits; ++i) {
      const bool v = p[i >> 3] >> (7 - (i & 7)) & 1;
      cell(!last_ && !v), cell(v);
    }
  }
  void byte(uint8_t v) { data(&v, 8); }
  void mark(uint16_t v) { for (int i = 15; i >= 0; --i) cell(v >> i & 1); }

private:
  bool last_ = false;
};

inline uint16_t stSum(uint16_t sum, uint8_t v) {
  sum = uint16_t(sum ^ v << 8);
  for (int i = 0; i < 8; ++i) sum = uint16_t(sum & 0x8000 ? sum << 1 ^ 0x1021 : sum << 1);
  return sum;
}

// A track of nine to eleven sectors of 512 bytes.
inline void stLaidOut(StTrack& t, const uint8_t* from, int track, int side, int sectors) {
  StCells c;
  const int gap = sectors < 10 ? 40 : sectors < 11 ? 30 : 1, begin = sectors < 11 ? 60 : 10, before = sectors < 11 ? 12 : 3, between = 22;
  for (int i = 0; i < begin; ++i) c.byte(0x4E);
  auto field = [&](std::vector<uint8_t> v) {
    uint16_t sum = 0xFFFF;
    for (int i = 0; i < 3; ++i) c.mark(0x4489), sum = stSum(sum, 0xA1);
    for (const uint8_t b : v) c.byte(b), sum = stSum(sum, b);
    c.byte(uint8_t(sum >> 8)), c.byte(uint8_t(sum));
  };
  for (int s = 0; s < sectors; ++s) {
    for (int i = 0; i < before; ++i) c.byte(0);
    field({0xFE, uint8_t(track), uint8_t(side), uint8_t(s + 1), 2});
    for (int i = 0; i < between; ++i) c.byte(0x4E);
    for (int i = 0; i < 12; ++i) c.byte(0);
    std::vector<uint8_t> v{0xFB};
    v.insert(v.end(), from + s * 512, from + s * 512 + 512);
    field(std::move(v));
    for (int i = 0; i < gap; ++i) c.byte(0x4E);
  }
  while (c.many < 100000) c.byte(0x4E);
  t.cells = std::move(c.out), t.many = c.many;
}

inline bool stPlain(const uint8_t* p, size_t size, StDisk& disk) {
  // (The boot sector says how it is laid out; where it says nothing, the size does.)
  int sectors = p[24] | p[25] << 8, sides = p[26] | p[27] << 8;
  if (sectors < 8 || sectors > 11 || sides < 1 || sides > 2 || size_t(sectors * sides) * 512 * 78 > size) {
    sectors = 0;
    for (int d = 2; d >= 1 && !sectors; --d)
      for (int n = 9; n <= 11 && !sectors; ++n)
        for (int t = 80; t <= 83 && !sectors; ++t) if (size_t(t * n * d) * 512 == size) sectors = n, sides = d;
    if (!sectors) return false;
  }
  const size_t whole = size_t(sectors) * 512;
  for (int t = 0; t < 86; ++t)
    for (int d = 0; d < sides; ++d) {
      const size_t at = size_t(t * sides + d) * whole;
      if (at + whole <= size) stLaidOut(disk.track[d][t], p + at, t, d, sectors), disk.any = true;
    }
  return disk.any;
}

// Magic Shadow Archiver: every track by itself, rows of the same byte written as E5, the byte, how many (16 bits).
inline bool stPacked(const std::vector<uint8_t>& f, StDisk& disk) {
  auto w = [&](size_t i) { return size_t(f[i]) << 8 | f[i + 1]; };
  if (f.size() < 12 || w(0) != 0x0E0F) return false;
  const size_t sectors = w(2), sides = w(4) + 1, first = w(6), last = w(8), whole = sectors * 512;
  if (sectors < 1 || sectors > 11 || sides > 2 || last > 85 || first > last) return false;
  size_t p = 10;
  for (size_t t = first; t <= last; ++t)
    for (size_t d = 0; d < sides; ++d) {
      if (p + 2 > f.size()) return disk.any;
      const size_t n = w(p), end = std::min(f.size(), p + 2 + n);
      std::vector<uint8_t> out;
      p += 2;
      if (n == whole) out.assign(f.begin() + long(p), f.begin() + long(end));
      else for (size_t i = p; i < end && out.size() < whole;) {
        if (f[i] == 0xE5 && i + 4 <= end) out.insert(out.end(), std::min(whole - out.size(), w(i + 2)), f[i + 1]), i += 4;
        else out.push_back(f[i++]);
      }
      p = end;
      out.resize(whole);
      stLaidOut(disk.track[d][t], out.data(), int(t), int(d), int(sectors)), disk.any = true;
    }
  return disk.any;
}

// Which pieces of a track were written at another speed on purpose (the program measures it): by the kind the image names.
template <class To> void stPaces(uint32_t kind, const std::vector<uint32_t>& begins, To&& to) {
  if (kind == 3 && begins.size() == 12) to(begins[4], begins[5], 0.95), to(begins[6], begins[7], 1.05);
  if (const char* test = std::getenv("AMPACE"); test && kind > 2) {
    for (const char* p = test; *p;) {
      const size_t block = size_t(std::atoi(p));
      if (!(p = std::strchr(p, ':'))) break;
      if (block + 1 < begins.size()) to(begins[block], begins[block + 1], std::atoi(p + 1) / 1000.0);
      if (!(p = std::strchr(p, ','))) break;
      ++p;
    }
    std::fprintf(stderr, "PACE kind %u, %zu pieces\n", kind, begins.size() - 1);
  }
}

// The Preservation Society's: records (a name, how long, a sum); IMGE says how a track is made up, DATA brings its pieces.
inline bool stPreserved(const std::vector<uint8_t>& b, StDisk& disk) {
  if (b.size() < 128 || std::memcmp(b.data(), "CAPS", 4) != 0) return false;
  auto l = [&](size_t i) { return i + 4 <= b.size() ? uint32_t(b[i]) << 24 | uint32_t(b[i + 1]) << 16 | uint32_t(b[i + 2]) << 8 | b[i + 3] : 0u; };
  struct Head { uint32_t track, side, start, cells, blocks, pace; };
  std::map<uint32_t, Head> heads;
  for (size_t p = 0; p + 12 <= b.size();) {
    const size_t h = p, whole = l(h + 4);
    if (whole < 12 || whole > b.size() - p) break;
    p += whole;
    if (!std::memcmp(&b[h], "IMGE", 4) && whole >= 80) heads[l(h + 12 + 13 * 4)] = {l(h + 12), l(h + 16), l(h + 12 + 6 * 4), l(h + 12 + 9 * 4), l(h + 12 + 10 * 4), l(h + 12 + 2 * 4)};
    if (std::memcmp(&b[h], "DATA", 4) != 0 || whole < 28) continue;
    const size_t d = p, size = l(h + 12);
    if (size > b.size() - p) break;
    p += size;
    const auto found = heads.find(l(h + 24));
    if (found == heads.end() || !size) continue;
    const Head& t = found->second;
    if (t.track > 85 || t.side > 1 || !t.blocks || t.cells < 1000 || t.cells > 400000 || uint64_t(t.blocks) * 32 > size) continue;
    StCells c;
    std::vector<std::pair<uint32_t, uint32_t>> loose;
    std::vector<uint32_t> begins;
    struct Piece { int kind; size_t at, bits; };
    // One list of pieces: the kind (5 bits) and how many bytes its size takes, the size, what it holds.
    auto pieces = [&](size_t at, bool inBits, bool gap) {
      std::vector<Piece> all;
      while (at < d + size) {
        const uint8_t head = b[at++];
        const int kind = head & 31;
        if (!kind) break;
        size_t n = 0;
        for (int k = head >> 5; k > 0 && at < d + size; --k) n = n << 8 | b[at++];
        // (In a gap: 1 = how many cells it goes on, 2 = what stands there; else 1 = marks, 2 = data, 3 = a gap, 4 = cells as they are, 5 = nothing certain.)
        if (gap && kind == 1) { all.push_back({1, 0, n}); continue; }
        const size_t bits = gap || inBits ? n : n * 8;
        if (!gap && kind == 5) { all.push_back({5, 0, bits}); continue; }
        if ((bits + 7) / 8 > d + size - at) break;
        all.push_back({kind, at, bits});
        at += (bits + 7) / 8;
      }
      return all;
    };
    for (uint32_t i = 0; i < t.blocks; ++i) {
      const size_t r = d + i * 32;
      const uint32_t gapCells = l(r + 4), gapAt = l(r + 8), flags = l(r + 20), dataAt = l(r + 28);
      const uint8_t usual = uint8_t(l(r + 24));
      const uint32_t from = c.many;
      begins.push_back(from);
      if (dataAt) for (const Piece& x : pieces(d + dataAt, flags & 4, false)) {
        if (x.kind == 1 || x.kind == 4) c.raw(&b[x.at], x.bits);
        else if (x.kind == 2 || x.kind == 3) c.data(&b[x.at], x.bits);
        else if (x.kind == 5) {
          const uint32_t begin = c.many;
          for (size_t k = 0; k < x.bits; ++k) c.cell(k & 1), c.cell(false);
          loose.push_back({begin, c.many});
        }
      }
      while (c.many < from + l(r)) c.byte(usual);
      // The gap behind it: from the front, and from its end backwards.
      const uint32_t end = c.many + gapCells;
      std::vector<uint8_t> back;
      size_t at = gapAt ? d + gapAt : 0;
      auto written = [&](StCells& to, const std::vector<Piece>& list, uint32_t most) {
        size_t many = 0;
        for (size_t k = 0; k < list.size(); ++k) {
          if (list[k].kind == 1) { many = list[k].bits; continue; }
          if (list[k].kind != 2 || !list[k].bits) continue;
          // (The last one without a number goes on to the end.)
          const size_t room = most > to.many ? most - to.many : 0, whole = many ? std::min<size_t>(many * (many > list[k].bits ? 1 : 1), room / 2) : room / 2;
          for (size_t done = 0; done < whole;) {
            const size_t n = std::min(list[k].bits, whole - done);
            to.data(&b[list[k].at], n), done += n;
          }
          many = 0;
        }
      };
      if (at && (flags & 1)) {
        const auto list = pieces(at, false, true);
        written(c, list, end);
        // (Behind this list's end stands the other one.)
        while (at < d + size && b[at] & 31) {
          size_t n = 0;
          const uint8_t head = b[at++];
          for (int k = head >> 5; k > 0 && at < d + size; --k) n = n << 8 | b[at++];
          if ((head & 31) == 2) at += (n + 7) / 8;
        }
        ++at;
      }
      if (at && (flags & 2)) {
        StCells tail;
        std::vector<Piece> list = pieces(at, false, true);
        size_t need = 0, many = 0;
        for (const Piece& x : list) {
          if (x.kind == 1) many = x.bits;
          else if (x.kind == 2) need += (many ? many : x.bits) * 2, many = 0;
        }
        const uint32_t room = end > c.many ? end - c.many : 0;
        written(tail, list, uint32_t(std::min<size_t>(need, room)));
        // (What is left before it: the first of it goes on backwards, or the usual byte.)
        uint8_t fill = usual;
        if (!(flags & 1)) for (const Piece& x : list) if (x.kind == 2 && x.bits >= 8) { fill = b[x.at]; break; }
        while (c.many + tail.many + 16 <= end) c.byte(fill);
        while (c.many + tail.many < end) c.cell(false);
        c.raw(tail.out.data(), tail.many);
      }
      while (c.many + 16 <= end) c.byte(usual);
      while (c.many < end) c.cell(false);
    }
    if (c.many < 1000) continue;
    StTrack& into = disk.track[t.side][t.track];
    // The pieces begin at the first one, the turn at the hole's pulse.
    const uint32_t shift = t.start % c.many;
    into.many = c.many, into.cells.assign((c.many + 7) / 8 + 1, 0);
    for (uint32_t i = 0; i < c.many; ++i)
      if (c.out[i >> 3] >> (7 - (i & 7)) & 1) { const uint32_t k = (i + shift) % c.many; into.cells[k >> 3] = uint8_t(into.cells[k >> 3] | 0x80 >> (k & 7)); }
    for (const auto& [f, to] : loose) into.loose.push_back({(f + shift) % c.many, (f + shift) % c.many + (to - f)});
    begins.push_back(c.many);
    stPaces(t.pace, begins, [&](uint32_t f, uint32_t to, double by) { if (to > f) into.paces.push_back({(f + shift) % c.many, (f + shift) % c.many + (to - f), by}); });
    disk.any = true;
  }
  return disk.any;
}

inline bool stDiskFrom(const std::vector<uint8_t>& f, StDisk& disk) {
  if (f.size() < 1024) return false;
  if (!std::memcmp(f.data(), "CAPS", 4)) return stPreserved(f, disk);
  if (f[0] == 0x0E && f[1] == 0x0F) return stPacked(f, disk);
  return f.size() >= 300000 && f.size() % 512 == 0 && stPlain(f.data(), f.size(), disk);
}

// One sector as the controller would read it; empty: it isn't there or is damaged.
inline std::vector<uint8_t> stSector(const StDisk& disk, int side, int track, int sector) {
  std::vector<uint8_t> out;
  if (track < 0 || track > 85 || side < 0 || side > 1) return out;
  const StTrack& t = disk.track[side][track];
  if (!t.many) return out;
  uint16_t seen = 0;
  bool mine = false;
  auto read = [&](uint32_t& p) {
    int v = 0;
    for (int i = 0; i < 16; ++i, ++p) if (i & 1) v = v << 1 | (t.at(p % t.many) ? 1 : 0);
    return uint8_t(v);
  };
  for (uint32_t i = 0; i < t.many + 12000; ++i) {
    seen = uint16_t(seen << 1 | (t.at(i % t.many) ? 1 : 0));
    if (seen != 0x4489) continue;
    uint32_t p = i + 1;
    uint16_t next = 0;
    for (int k = 0; k < 16; ++k) next = uint16_t(next << 1 | (t.at((p + uint32_t(k)) % t.many) ? 1 : 0));
    if (next == 0x4489) continue;  // (the last of the three)
    const uint8_t kind = read(p);
    if (kind == 0xFE) {
      const uint8_t c = read(p);
      read(p);
      const uint8_t r = read(p), n = read(p);
      mine = c == track && r == sector && (n & 3) == 2;
    } else if ((kind == 0xFB || kind == 0xF8) && mine) {
      uint16_t sum = 0xFFFF;
      for (int k = 0; k < 3; ++k) sum = stSum(sum, 0xA1);
      sum = stSum(sum, kind);
      for (int k = 0; k < 512; ++k) out.push_back(read(p)), sum = stSum(sum, out.back());
      sum = stSum(sum, read(p)), sum = stSum(sum, read(p));
      if (!sum) return out;
      out.clear(), mine = false;
    }
    seen = 0;
  }
  return out;
}

struct StFile {
  std::string folder, name;  // "\\GAMES\\", "PLAY.PRG"
  uint32_t size;
};
// The programs of a disk, the likeliest to be the game first.
inline std::vector<StFile> stPrograms(const StDisk& disk) {
  std::vector<StFile> all;
  const std::vector<uint8_t> boot = stSector(disk, 0, 0, 1);
  if (boot.empty()) return all;
  // (There are always two tables, whatever the disk says: the machine never looks.)
  const int each = boot[13], reserved = boot[14] | boot[15] << 8, fats = 2, entries = boot[17] | boot[18] << 8, fat = boot[22] | boot[23] << 8, sectors = boot[24] | boot[25] << 8, sides = boot[26] | boot[27] << 8;
  if (each < 1 || each > 8 || entries > 512 || !fat || fat > 20 || sectors < 5 || sectors > 12 || sides < 1 || sides > 2) return all;
  auto sector = [&](int n) { return stSector(disk, n / sectors % sides, n / sectors / sides, n % sectors + 1); };
  const int root = std::max(1, reserved) + fats * fat, data = root + (entries * 32 + 511) / 512;
  std::vector<uint8_t> table;
  for (int i = 0; i < fat; ++i) {
    auto s = sector(std::max(1, reserved) + i);
    s.resize(512);
    table.insert(table.end(), s.begin(), s.end());
  }
  struct Folder { std::string path; std::vector<uint8_t> list; int deep; };
  std::vector<Folder> open(1, Folder{"\\", {}, 0});
  for (int i = root; i < data; ++i) {
    auto s = sector(i);
    s.resize(512);
    open[0].list.insert(open[0].list.end(), s.begin(), s.end());
  }
  for (size_t f = 0; f < open.size() && f < 24; ++f) {
    const Folder now = open[f];
    for (size_t i = 0; i + 32 <= now.list.size() && now.list[i]; i += 32) {
      const uint8_t* e = &now.list[i];
      if (e[0] == 0xE5 || e[0] == '.' || (e[11] & 8)) continue;
      std::string name, kind;
      bool plain = true;
      for (int k = 0; k < 11; ++k) if (e[k] != ' ') (k < 8 ? name : kind) += char(e[k]), plain &= e[k] > ' ' && e[k] < 0x7F;
      if (!plain || name.empty()) continue;
      const std::string whole = kind.empty() ? name : name + "." + kind;
      if (e[11] & 16) {
        if (now.deep >= 2 || whole == "AUTO") continue;
        Folder in{now.path + whole + "\\", {}, now.deep + 1};
        int c = e[26] | e[27] << 8;
        for (int guard = 0; guard < 40 && c >= 2 && c < 0xFF0; ++guard) {
          for (int k = 0; k < each; ++k) {
            auto s = sector(data + (c - 2) * each + k);
            s.resize(512);
            in.list.insert(in.list.end(), s.begin(), s.end());
          }
          const size_t at = size_t(c) * 3 / 2;
          if (at + 1 >= table.size()) break;
          const int two = table[at] | table[at + 1] << 8;
          c = c & 1 ? two >> 4 : two & 0xFFF;
        }
        open.push_back(std::move(in));
      } else if (kind == "PRG" || kind == "APP" || kind == "TOS" || kind == "TTP") {
        all.push_back({now.path, whole, uint32_t(e[28] | e[29] << 8 | e[30] << 16) | uint32_t(e[31]) << 24});
      }
    }
  }
  auto worth = [](const StFile& f) {
    int v = f.folder.size() > 1 ? -3 : 0;
    for (const char* w : {"START", "BOOT", "RUN", "LOAD", "GAME", "PLAY", "MAIN", "GO."}) if (f.name.find(w) != std::string::npos) { v += 4; break; }
    for (const char* w : {"INSTAL", "SETUP", "COPY", "FORMAT", "CONFIG", "EDIT", "READ", "PRINT", "HARD", "HD"}) if (f.name.find(w) != std::string::npos) { v -= 5; break; }
    return v;
  };
  std::stable_sort(all.begin(), all.end(), [&](const StFile& a, const StFile& b) { return worth(a) != worth(b) ? worth(a) > worth(b) : a.size > b.size; });
  return all;
}

}  // namespace
}  // namespace gamemusic
