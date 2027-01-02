// Amiga games: floppy disks as their sectors (.adf), as the Software Preservation Society keeps them (.ipf), and archives of
// files or of disks (.lha, as games prepared for the hard disk come). What lies on a disk is listed as files, unpacked where
// one of the packers of the time was at work; the songs in them are found as in a DOS game's files (dos.cpp).
#include "amiga.h"

#include <zlib.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <map>
#include <set>

#include "../gamemusic/amiga_songs.h"
#include "../gamemusic/internal.h"
#include "../gamemusic/n64_music.h"

namespace gamemusic {

namespace {

using Bytes = std::vector<uint8_t>;
constexpr size_t kSector = 512, kSectors = 1760, kDisk = kSector * kSectors;

uint32_t long_(const uint8_t* p) { return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3]; }

class Held : public Source {
public:
  Held(std::shared_ptr<const std::vector<std::pair<std::string, Bytes>>> all, size_t which) : all_(std::move(all)), bytes_((*all_)[which].second) {}
  int64_t size() const override { return int64_t(bytes_.size()); }
  bool read(int64_t offset, void* to, size_t length) override {
    if (!liesIn(offset, length, size())) return false;
    std::memcpy(to, bytes_.data() + offset, length);
    return true;
  }

private:
  std::shared_ptr<const std::vector<std::pair<std::string, Bytes>>> all_;
  const Bytes& bytes_;
};

// --- Packers ---------------------------------------------------------------------------------------------------------------
// Each: empty when it is no such file, or damaged. `end`: the place after it.

// PowerPacker: read from the end to the front.
Bytes powerPacked(const uint8_t* d, size_t size) {
  if (size < 16 || std::memcmp(d, "PP20", 4) != 0) return {};
  const size_t want = long_(d + size - 4) >> 8;
  if (!want || want > (8u << 20)) return {};
  Bytes out(want);
  size_t at = size - 4, left = want;
  uint32_t held = 0;
  int have = 0;
  bool bad = false;
  const auto bits = [&](int n) {
    uint32_t v = 0;
    while (have < n) {
      if (at <= 8) { bad = true; return 0u; }
      held |= uint32_t(d[--at]) << have, have += 8;
    }
    have -= n;
    while (n--) v = v << 1 | (held & 1), held >>= 1;
    return v;
  };
  bits(d[size - 1] & 31);
  while (left && !bad) {
    if (!bits(1)) {
      size_t n = 1;
      uint32_t x;
      do n += x = bits(2); while (x == 3 && !bad);
      while (n-- && left && !bad) out[--left] = uint8_t(bits(8));
      if (!left) break;
    }
    uint32_t x = bits(2);
    size_t n = x + 2, off;
    int wide = d[4 + x];
    if (wide > 16) return {};
    if (x == 3) {
      if (!bits(1)) wide = 7;
      off = bits(wide);
      do n += x = bits(3); while (x == 7 && !bad);
    } else {
      off = bits(wide);
    }
    if (left + off >= want) return {};
    while (n-- && left) { const uint8_t c = out[left + off]; out[--left] = c; }
  }
  return bad ? Bytes{} : out;
}

// Turtle Smasher: bytes, and copies of 3 to 18 from up to 4095 back.
Bytes turtlePacked(const uint8_t* d, size_t size, size_t& end) {
  if (size < 12 || std::memcmp(d, "TPWM", 4) != 0) return {};
  const size_t want = long_(d + 4);
  if (!want || want > (8u << 20)) return {};
  Bytes out;
  out.reserve(want);
  size_t at = 8;
  while (out.size() < want) {
    if (at >= size) return {};
    const uint8_t signs = d[at++];
    for (int k = 7; k >= 0 && out.size() < want; --k) {
      if (signs >> k & 1) {
        if (at + 2 > size) return {};
        const size_t back = size_t(d[at] & 0xF0) << 4 | d[at + 1];
        size_t n = (d[at] & 15) + 3;
        at += 2;
        if (!back || back > out.size()) return {};
        while (n-- && out.size() < want) out.push_back(out[out.size() - back]);
      } else {
        if (at >= size) return {};
        out.push_back(d[at++]);
      }
    }
  }
  end = at;
  return out;
}

// File Imploder ("IMP!", "ATN!"): read from the end too; the last part of the file holds its beginning and the tables.
Bytes imploded(const uint8_t* d, size_t size, size_t& end) {
  if (size < 0x40 || (std::memcmp(d, "IMP!", 4) != 0 && std::memcmp(d, "ATN!", 4) != 0)) return {};
  const size_t want = long_(d + 4), tail = long_(d + 8);
  if (!want || want > (8u << 20) || tail < 12 || tail + 0x2E > size || (tail & 1)) return {};
  Bytes in(d, d + tail);
  const uint8_t* t = d + tail;
  std::memcpy(in.data(), t + 8, 4), std::memcpy(in.data() + 4, t + 4, 4), std::memcpy(in.data() + 8, t, 4);
  size_t at = tail - (t[0x10] & 0x80 ? 0 : 1), literals = long_(t + 12), left = want;
  uint8_t held = t[0x11];
  const uint8_t* table = t + 0x12;
  static constexpr uint8_t base[4] = {6, 10, 10, 18}, extra[12] = {1, 1, 1, 1, 2, 3, 3, 4, 4, 5, 7, 14};
  bool bad = false;
  const auto bit = [&]() -> int {
    int b = held >> 7;
    held = uint8_t(held << 1);
    if (!held) {
      if (!at) { bad = true; return 0; }
      held = in[--at], b = held >> 7, held = uint8_t(held << 1 | 1);
    }
    return b;
  };
  const auto bits = [&](int n) { uint32_t v = 0; while (n--) v = v << 1 | uint32_t(bit()); return v; };
  const auto reach = [&](int i) { return size_t(table[i * 2]) << 8 | table[i * 2 + 1]; };
  Bytes out(want);
  for (;;) {
    if (literals > left || literals > at) return {};
    while (literals--) out[--left] = in[--at];
    if (!left) break;
    int choice = 0;
    size_t n = 1;
    if (!bit()) choice = 0, n = 1;
    else if (!bit()) choice = 1, n = 2;
    else if (!bit()) choice = 2, n = 3;
    else if (choice = 3; !bit()) n = 4;
    else if (!bit()) n = 5 + bits(3);
    else {
      if (!at || !in[at - 1]) return {};
      n = size_t(in[--at]) - 1;
    }
    size_t y = 0;
    int x = choice;
    if (bit()) { if (bit()) y = base[x], x += 8; else y = 2, x += 4; }
    literals = y + bits(extra[x]);
    size_t from = left + 1;
    x = choice;
    if (bit()) { if (bit()) from += reach(choice + 4), x += 8; else from += reach(choice), x += 4; }
    from += bits(table[16 + x] & 31);
    if (bad || from > want || n + 1 > left) return {};
    do out[--left] = out[--from]; while (n--);
  }
  end = tail + 0x2E;
  return bad ? Bytes{} : out;
}

Bytes unpackedAt(const uint8_t* d, size_t size, size_t& end) {
  if (size < 20) return {};
  if (d[0] == 'R') return rncPlain(d, size, end);
  if (d[0] == 'T') return turtlePacked(d, size, end);
  if (d[0] == 'I' || d[0] == 'A') return imploded(d, size, end);
  return {};
}

// --- The disk ---------------------------------------------------------------------------------------------------------------

struct Disk {
  Bytes sectors = Bytes(kDisk);
  std::vector<uint8_t> there = std::vector<uint8_t>(kSectors);
};

// Two halves, the odd bits and the even ones, back into one.
void joined(const uint8_t* odd, const uint8_t* even, size_t half, uint8_t* out) {
  static const auto spread = [] {
    std::array<uint16_t, 256> t{};
    for (int x = 0; x < 256; ++x) for (int i = 0; i < 8; ++i) t[size_t(x)] = uint16_t(t[size_t(x)] | (x >> i & 1) << (2 * i));
    return t;
  }();
  for (size_t i = 0; i < half; ++i) {
    const uint16_t v = uint16_t(spread[odd[i]] << 1 | spread[even[i]]);
    out[i * 2] = uint8_t(v >> 8), out[i * 2 + 1] = uint8_t(v);
  }
}

// Records (name, length, check sum); a track's bytes stand behind its DATA record, decoded but for the two halves: for every
// block a list of pieces, of which 1 is a sync mark and 2 the data.
bool preserved(const Bytes& b, Disk& disk) {
  if (b.size() < 128 || std::memcmp(b.data(), "CAPS", 4) != 0) return false;
  struct Track { uint32_t cylinder, side, blocks; };
  std::map<uint32_t, Track> tracks;
  bool any = false;
  for (size_t p = 0; p + 12 <= b.size();) {
    const uint8_t* h = b.data() + p;
    const size_t whole = long_(h + 4);
    if (whole < 12 || whole > b.size() - p) break;
    p += whole;
    if (std::memcmp(h, "IMGE", 4) == 0 && whole >= 80) tracks[long_(h + 12 + 13 * 4)] = {long_(h + 12), long_(h + 16), long_(h + 12 + 10 * 4)};
    if (std::memcmp(h, "DATA", 4) != 0 || whole < 28) continue;
    const size_t size = long_(h + 12);
    if (size > b.size() - p) break;
    const auto track = tracks.find(long_(h + 24));
    const uint8_t* d = b.data() + p;
    p += size;
    if (track == tracks.end() || uint64_t(track->second.blocks) * 32 > size) continue;
    for (uint32_t i = 0; i < track->second.blocks; ++i) {
      const bool inBits = long_(d + i * 32 + 20) & 4;
      size_t at = long_(d + i * 32 + 28);
      Bytes got;
      while (at && at < size) {
        const uint8_t head = d[at++];
        const int kind = head & 31;
        if (!kind) break;
        size_t n = 0;
        for (int k = head >> 5; k > 0 && at < size; --k) n = n << 8 | d[at++];
        if (inBits) n = (n + 7) / 8;
        if (kind == 5) continue;
        if (n > size - at) break;
        if (kind == 2) got.insert(got.end(), d + at, d + at + n);
        at += n;
      }
      if (got.size() < 540) continue;
      uint8_t info[4];
      joined(got.data(), got.data() + 2, 2, info);
      if (info[0] != 0xFF || info[1] != track->second.cylinder * 2 + track->second.side || info[2] > 10) continue;
      const size_t n = size_t(info[1]) * 11 + info[2];
      if (n >= kSectors) continue;
      joined(got.data() + 28, got.data() + 284, 256, disk.sectors.data() + n * kSector);
      disk.there[n] = 1, any = true;
    }
  }
  return any;
}

std::string named(const uint8_t* p, size_t n) {
  std::string out;
  for (size_t i = 0; i < n; ++i) {
    const uint8_t c = p[i];
    if (c == '/' || c < 32) out += '_';
    else if (c < 128) out += char(c);
    else out += char(0xC0 | c >> 6), out += char(0x80 | (c & 63));
  }
  return out;
}

// The files of a disk with AmigaDOS's own order: a head for each folder and file, the names in chains.
size_t listed(const Disk& disk, const std::string& under, std::vector<std::pair<std::string, Bytes>>& files) {
  const auto sector = [&](uint32_t n) -> const uint8_t* { return n > 0 && n < kSectors && disk.there[n] ? disk.sectors.data() + n * kSector : nullptr; };
  const uint8_t* root = sector(880);
  if (!disk.there[0] || std::memcmp(disk.sectors.data(), "DOS", 3) != 0 || !root || long_(root) != 2) return 0;
  const bool plain = disk.sectors[3] & 1;  // (the newer order: a sector of a file is all data)
  std::set<uint32_t> seen;
  size_t whole = 0;
  const std::function<void(const uint8_t*, const std::string&, int)> walk = [&](const uint8_t* head, const std::string& path, int depth) {
    for (size_t i = 6; i < 78; ++i) {
      for (uint32_t n = long_(head + i * 4); n && seen.insert(n).second;) {
        const uint8_t* x = sector(n);
        if (!x) break;
        const std::string name = path + named(x + 433, std::min<size_t>(30, x[432]));
        const uint32_t kind = long_(x + 508);
        if (kind == 2 && depth < 8) walk(x, name + "/", depth + 1);
        if (kind == 0xFFFFFFFDu) {
          const size_t size = long_(x + 324);
          Bytes data;
          const uint8_t* part = x;
          for (int guard = 0; part && guard < 64 && data.size() < size; ++guard) {
            const uint32_t count = std::min<uint32_t>(72, long_(part + 8));
            for (uint32_t k = 0; k < count; ++k) {
              const uint8_t* s = sector(long_(part + (77 - k) * 4));
              const size_t most = plain ? 512 : 488;
              if (!s) data.resize(data.size() + most);
              else if (plain) data.insert(data.end(), s, s + 512);
              else data.insert(data.end(), s + 24, s + 24 + std::min<size_t>(488, long_(s + 12)));
            }
            part = sector(long_(part + 504));
          }
          if (size <= kDisk) {
            data.resize(std::min(size, data.size()));
            whole += data.size();
            if (!data.empty()) files.emplace_back(name, std::move(data));
          }
        }
        n = long_(x + 496);
      }
    }
  };
  walk(root, under, 0);
  return whole;
}

void addDisk(const Disk& disk, const std::string& under, std::vector<std::pair<std::string, Bytes>>& files) {
  const size_t whole = listed(disk, under, files);
  // A disk with an order of its own: all of it, as one file.
  const size_t there = size_t(std::count(disk.there.begin(), disk.there.end(), 1)) * kSector;
  if (whole * 3 < there) files.emplace_back(under + "disk", disk.sectors);
}

bool plainDisk(const Bytes& b, Disk& disk) {
  if (b.size() < kDisk || b.size() > kDisk + 5 * 11 * 1024) return false;  // (some have up to five cylinders more)
  std::memcpy(disk.sectors.data(), b.data(), kDisk);
  std::fill(disk.there.begin(), disk.there.end(), 1);
  return true;
}

// What is packed comes out, in a file as a whole or anywhere in it.
void unpackAll(std::vector<std::pair<std::string, Bytes>>& files) {
  std::vector<std::pair<std::string, Bytes>> more;
  for (auto& [name, b] : files) {
    for (int depth = 0; depth < 3; ++depth) {
      size_t end = 0;
      Bytes x = b.size() > 4 && b[0] == 'P' ? powerPacked(b.data(), b.size()) : unpackedAt(b.data(), b.size(), end);
      if (x.empty() || (end && end + 4096 < b.size())) break;
      b = std::move(x);
    }
    for (size_t at = 0; at + 20 < b.size();) {
      const uint8_t* d = b.data() + at;
      const bool mark = (d[0] == 'R' && d[1] == 'N' && d[2] == 'C' && (d[3] == 1 || d[3] == 2)) || (d[0] == 'T' && std::memcmp(d, "TPWM", 4) == 0) || (d[0] == 'I' && std::memcmp(d, "IMP!", 4) == 0) || (d[0] == 'A' && std::memcmp(d, "ATN!", 4) == 0);
      size_t end = 0;
      Bytes x = mark ? unpackedAt(d, b.size() - at, end) : Bytes{};
      if (x.empty() || !end) { ++at; continue; }
      char text[24];
      std::snprintf(text, sizeof text, ".%06x", unsigned(at));
      more.emplace_back(name + text, std::move(x));
      at += end;
    }
  }
  for (auto& m : more) files.push_back(std::move(m));
}

// --- Archives (.lha) ---------------------------------------------------------------------------------------------------------

struct Bits {
  const uint8_t* p;
  size_t size, at = 0;
  uint32_t held = 0;
  int have = 0;
  bool over = false;
  uint32_t get(int n) {
    while (have < n) { if (at >= size + 4) over = true; held = held << 8 | (at < size ? p[at] : 0), ++at, have += 8; }
    have -= n;
    return n ? held >> have & ((1u << n) - 1) : 0;
  }
};

// Codes by their lengths, the shorter first, then in the order of what they stand for.
struct Codes {
  int only = -1;
  std::array<uint16_t, 17> count{};
  std::vector<uint16_t> order;
  bool set(const std::vector<uint8_t>& lengths) {
    only = -1, count = {}, order.clear();
    for (const uint8_t n : lengths) { if (n > 16) return false; ++count[n]; }
    count[0] = 0;
    for (int n = 1; n <= 16; ++n) for (size_t i = 0; i < lengths.size(); ++i) if (lengths[i] == n) order.push_back(uint16_t(i));
    return !order.empty();
  }
  int get(Bits& b) const {
    if (only >= 0) return only;
    int code = 0, first = 0, index = 0;
    for (int n = 1; n <= 16; ++n) {
      code |= int(b.get(1));
      if (code - count[size_t(n)] < first) return order[size_t(index + code - first)];
      index += count[size_t(n)], first = (first + count[size_t(n)]) << 1, code <<= 1;
    }
    b.over = true;
    return 0;
  }
};

// The ways -lh5-, -lh6- and -lh7-: they differ in how far back a copy may lie.
Bytes lhUnpacked(const uint8_t* d, size_t size, size_t want, int reach) {
  Bits b{d, size};
  Bytes out;
  out.reserve(want);
  Codes help, bytes, back;
  const auto lengths = [&](Codes& c, int most, int wide, int special) {
    const int n = int(b.get(wide));
    if (!n) { c.only = int(b.get(wide)); return c.only < most; }
    std::vector<uint8_t> list;
    while (int(list.size()) < n && !b.over) {
      int v = int(b.get(3));
      if (v == 7) while (b.get(1) && !b.over) ++v;
      list.push_back(uint8_t(v));
      if (int(list.size()) == special) for (int k = int(b.get(2)); k > 0; --k) list.push_back(0);
    }
    return int(list.size()) <= most + 3 && c.set(list);
  };
  while (out.size() < want) {
    int left = int(b.get(16));
    if (!left) left = 65536;
    if (!lengths(help, 19, 5, 3)) return {};
    if (const int n = int(b.get(9)); !n) {
      bytes.only = int(b.get(9));
    } else {
      std::vector<uint8_t> list;
      while (int(list.size()) < n && !b.over) {
        const int v = help.get(b);
        if (v > 2) list.push_back(uint8_t(v - 2));
        else list.insert(list.end(), size_t(v == 0 ? 1 : v == 1 ? int(b.get(4)) + 3 : int(b.get(9)) + 20), 0);
      }
      if (list.size() > 510 + 20 || !bytes.set(list)) return {};
    }
    if (!lengths(back, reach + 1, reach > 13 ? 5 : 4, -1)) return {};
    while (left-- && out.size() < want) {
      if (b.over) return {};
      const int c = bytes.get(b);
      if (c < 256) { out.push_back(uint8_t(c)); continue; }
      const int j = back.get(b);
      const size_t from = (j ? (size_t(1) << (j - 1)) + b.get(j - 1) : 0) + 1;
      if (from > out.size()) return {};
      for (int n = c - 256 + 3; n-- && out.size() < want;) out.push_back(out[out.size() - from]);
    }
  }
  return out;
}

// An archive's files; empty when it is none.
std::vector<std::pair<std::string, Bytes>> archived(const Bytes& b) {
  std::vector<std::pair<std::string, Bytes>> files;
  size_t whole = 0;
  for (size_t p = 0; p + 24 < b.size() && b[p];) {
    const uint8_t* h = b.data() + p;
    if (h[2] != '-' || h[3] != 'l' || h[6] != '-' || h[20] > 2) break;
    const auto little = [&](size_t at, int n) { size_t v = 0; for (int i = n; i-- > 0;) v = v << 8 | (at + size_t(i) < b.size() ? b[at + size_t(i)] : 0); return v; };
    size_t packed = little(p + 7, 4), size = little(p + 11, 4), data, extra = 0;
    std::string name, folder;
    if (h[20] == 2) {
      data = p + little(p, 2), extra = p + 24;
    } else {
      data = p + h[0] + 2;
      if (p + 22 + h[21] > b.size()) break;
      name = named(h + 22, h[21]);
      // (A comment stands behind a nought.)
      for (size_t i = 0; i < h[21]; ++i) if (!h[22 + i]) { name = named(h + 22, i); break; }
      for (size_t i = 0, k = 0; i < h[21] && k < name.size(); ++i, ++k) if (h[22 + i] == '/' || h[22 + i] == '\\') name[k] = '/';
      if (h[20] == 1) extra = data - 2;
    }
    if (extra) for (size_t n; extra + 2 <= b.size() && (n = little(extra, 2)) >= 3 && extra + 2 + n <= b.size(); extra += n) {
      const uint8_t* x = b.data() + extra + 2;
      if (x[0] == 1) name = named(x + 1, n - 3);
      if (x[0] == 2) for (folder.clear(); const uint8_t c : std::vector<uint8_t>(x + 1, x + n - 2)) folder += c == 0xFF || c == '/' || c == '\\' ? '/' : c < 128 && c >= 32 ? char(c) : '_';
      if (h[20] == 1) data += n, packed -= std::min(packed, n);
    }
    if (data > b.size() || packed > b.size() - data || size > (64u << 20) || (whole += size) > (256u << 20)) break;
    const std::string way(h + 2, h + 7);
    Bytes out;
    if (way == "-lh0-" || way == "-lz4-") out.assign(b.data() + data, b.data() + data + std::min(packed, size));
    else if (way == "-lh4-" || way == "-lh5-") out = lhUnpacked(b.data() + data, packed, size, 13);
    else if (way == "-lh6-") out = lhUnpacked(b.data() + data, packed, size, 15);
    else if (way == "-lh7-") out = lhUnpacked(b.data() + data, packed, size, 16);
    if (!folder.empty() && folder.back() != '/') folder += '/';
    if (!out.empty()) files.emplace_back(folder + name, std::move(out));
    p = data + packed;
  }
  return files;
}

// --- All of it -----------------------------------------------------------------------------------------------------------------

using Files = std::vector<std::pair<std::string, Bytes>>;

// One disk or archive: its files under `under`, and what it is known by; empty: neither.
std::string addImage(const std::shared_ptr<Source>& image, const std::string& kind, const std::string& under, Files& files) {
  if (!image || image->size() < 1024 || image->size() > (64 << 20)) return {};
  uint8_t head[8] = {};
  if (!image->read(0, head, sizeof head)) return {};
  // (Archives by their names only: some Super Nintendo cartridges begin with one that their makers left there.)
  const bool kept = std::memcmp(head, "CAPS", 4) == 0, archive = (kind == "lha" || kind == "lzh") && head[2] == '-' && head[3] == 'l' && (head[4] == 'h' || head[4] == 'z') && head[6] == '-';
  if (!kept && !archive && kind != "adf" && kind != "adz") return {};
  Bytes b(size_t(image->size()));
  if (!image->read(0, b.data(), b.size())) return {};
  if (b[0] == 0x1F && b[1] == 0x8B) {
    Bytes out(kDisk + 56 * 1024);
    z_stream z{};
    if (inflateInit2(&z, 15 + 16) != Z_OK) return {};
    z.next_in = b.data(), z.avail_in = uInt(b.size()), z.next_out = out.data(), z.avail_out = uInt(out.size());
    inflate(&z, Z_FINISH);
    out.resize(out.size() - z.avail_out);
    inflateEnd(&z);
    b = std::move(out);
  }
  char sign[32];
  if (archive) {
    auto inside = archived(b);
    if (inside.empty()) return {};
    uint32_t sum = 0;
    for (auto& [name, bytes] : inside) {
      sum ^= uint32_t(crc32(0, bytes.data(), uInt(bytes.size())));
      Disk disk;
      if (plainDisk(bytes, disk)) addDisk(disk, under + name + "/", files);
      else files.emplace_back(under + name, std::move(bytes));
    }
    std::snprintf(sign, sizeof sign, "\n%08x+%zu", unsigned(sum), inside.size());
    return sign;
  }
  Disk disk;
  if (!(kept ? preserved(b, disk) : plainDisk(b, disk))) return {};
  // (One disk is the same disk in every kind of file, unless most of it is written in a way of its own.)
  const bool whole = std::count(disk.there.begin(), disk.there.end(), 1) >= 1600;
  std::snprintf(sign, sizeof sign, "\n%08lx", static_cast<unsigned long>(whole ? crc32(0, disk.sectors.data(), uInt(kDisk)) : crc32(0, b.data(), uInt(b.size()))));
  addDisk(disk, under, files);
  return sign;
}

// Songs that come as two files, the notes and the samples, are put into one.
void joinSongs(Files& files) {
  const auto small = [](std::string s) { for (char& c : s) c = char(std::tolower(static_cast<unsigned char>(c))); return s; };
  const auto folder = [](const std::string& p) { const size_t at = p.rfind('/'); return at == std::string::npos ? std::string() : p.substr(0, at + 1); };
  const size_t count = files.size();
  // (MaxTrax: songs without samples of their own take those of the file that has most of what they ask for.)
  std::vector<std::pair<size_t, MaxtraxParts>> max;
  for (size_t i = 0; i < count; ++i) if (MaxtraxParts parts; files[i].second.size() > 16 && maxtraxParts(files[i].second.data(), files[i].second.size(), parts)) max.emplace_back(i, std::move(parts));
  for (const auto& [i, parts] : max) {
    if (!parts.songs) continue;
    size_t best = i, worth = 0;
    if (parts.has.empty()) for (const auto& [k, other] : max) {
      size_t w = other.has.empty() ? 0 : 1;
      for (const int n : parts.wants) w += size_t(std::count(other.has.begin(), other.has.end(), n)) * 2;
      if (w > worth) worth = w, best = k;
    }
    if (parts.has.empty() && !worth) continue;
    const std::string name = files[i].first.substr(0, files[i].first.rfind('.') == std::string::npos || files[i].first.rfind('.') < files[i].first.rfind('/') + 1 ? std::string::npos : files[i].first.rfind('.'));
    files.emplace_back(name + ".mxtx", amigaJoined("MXTX", files[i].second, best == i ? Bytes() : files[best].second));
  }
  // (Richard Joseph's: "ICEBASE.SNG" and "ICEBASE.INS", or the samples behind the song. The song knows how long its samples are.)
  const auto stem = [&](size_t i) { return small(files[i].first.substr(0, files[i].first.rfind('.'))); };
  for (size_t i = 0; i < count; ++i) {
    const auto [size, need] = rjpSizes(files[i].second.data(), files[i].second.size());
    if (!size) continue;
    const std::string name = files[i].first.substr(0, std::max(files[i].first.rfind('.'), files[i].first.rfind('/') + 1)) + ".rjp";
    const Bytes& song = files[i].second;
    for (size_t gap = 0; gap < 3; ++gap) if (size + gap + need <= song.size() + 2 && size + gap + 4 < song.size() && std::memcmp(song.data() + size + gap, "RJP1", 4) == 0) {
      files.emplace_back(name, amigaJoined("RJP1", Bytes(song.begin(), song.begin() + long(size)), Bytes(song.begin() + long(size + gap), song.end())));
      break;
    }
    if (files.back().first == name && files.size() > count) continue;
    size_t best = count;
    int worth = 0;
    for (size_t k = 0; k < count; ++k) {
      const Bytes& s = files[k].second;
      if (s.size() < 16 || std::memcmp(s.data(), "RJP1", 4) != 0 || std::memcmp(s.data() + 4, "SMOD", 4) == 0 || s.size() + 2 < need) continue;
      const int w = (s.size() <= need + 2 ? 4 : 0) + (stem(k) == stem(i) ? 2 : 0) + (folder(files[k].first) == folder(files[i].first) ? 1 : 0);
      if (w > worth) worth = w, best = k;
    }
    if (best < count) files.emplace_back(name, amigaJoined("RJP1", Bytes(song.begin(), song.begin() + long(size)), files[best].second));
  }
  for (size_t i = 0; i < count; ++i) {
    const Bytes& song = files[i].second;
    if (song.size() < 0x200 || song.size() > (1 << 20) || std::memcmp(song.data(), "TFMX", 4) != 0) continue;
    const std::string under = folder(files[i].first), own = small(files[i].first.substr(under.size()));
    std::string wanted = own;
    if (const size_t at = wanted.find("mdat"); at != std::string::npos) wanted.replace(at, 4, "smpl");
    std::vector<size_t> parts;
    for (size_t k = 0; k < count; ++k) if (k != i && small(files[k].first) == small(under) + wanted) parts = {k};
    if (parts.empty()) {
      const std::string stem = own.substr(0, own.rfind('.'));
      for (size_t k = 0; k < count; ++k) if (k != i && folder(files[k].first) == under) {
        const std::string n = small(files[k].first.substr(under.size()));
        if (n.compare(0, stem.size(), stem) == 0 && (n.find(".smp") != std::string::npos || n.find(".sam") != std::string::npos)) parts.push_back(k);
      }
      std::sort(parts.begin(), parts.end(), [&](size_t a, size_t c) { return small(files[a].first) < small(files[c].first); });
    }
    if (parts.empty()) continue;
    Bytes samples;
    for (const size_t k : parts) samples.insert(samples.end(), files[k].second.begin(), files[k].second.end());
    std::string name = files[i].first.substr(under.size());
    if (own.compare(0, 5, "mdat.") == 0) name = name.substr(5);
    else if (own == "mdat") name = "Music";
    else name = name.substr(0, name.rfind('.'));
    files.emplace_back(under + name + ".tfmx", amigaJoined("TFMX", song, samples));
  }
}

// The disks as they are, for the machine: "AMDISKS", how many, and before each its size. (Read only when it is wanted.)
std::shared_ptr<Source> machineDisks(const AmigaDisks& disks) {
  Bytes all{'A', 'M', 'D', 'I', 'S', 'K', 'S', 0, 0, 0, 0, 0};
  auto l = [&](size_t v) { for (int i = 0; i < 4; ++i) all.push_back(uint8_t(v >> (8 * i))); };
  for (const auto& [name, image] : disks) {
    const size_t size = size_t(image->size()), at = all.size() + 4;
    l(size), all.resize(at + size);
    if (!image->read(0, &all[at], size)) return nullptr;
    ++all[8];
  }
  auto held = std::make_shared<Files>();
  held->emplace_back(kAmigaMachine, std::move(all));
  return std::make_shared<Held>(std::shared_ptr<const Files>(std::move(held)), 0);
}

std::unique_ptr<Container> asGame(std::shared_ptr<Files> files, std::vector<std::string> signs, const char* format = "Amiga", const char* known = "amiga", AmigaDisks machine = {}) {
  if (files->empty()) return nullptr;
  unpackAll(*files);
  joinSongs(*files);
  std::vector<Entry> entries;
  for (size_t i = 0; i < files->size(); ++i) entries.push_back({(*files)[i].first, int64_t(i), int64_t((*files)[i].second.size())});
  machine.erase(std::remove_if(machine.begin(), machine.end(), [](const auto& d) { const std::string k = extensionOf(d.first); return !d.second || (k != "ipf" && k != "adf") || d.second->size() > (6 << 20); }), machine.end());
  if (machine.size() > 4) machine.resize(4);
  if (!machine.empty()) {
    int64_t size = 12;
    for (const auto& [name, image] : machine) size += 4 + image->size();
    entries.push_back({kAmigaMachine, -1, size});
  }
  std::shared_ptr<const Files> held = std::move(files);
  auto container = std::make_unique<ListedContainer>(format, nullptr, std::move(entries), [held, machine](const Entry& e) -> std::shared_ptr<Source> {
    if (e.offset < 0) return machineDisks(machine);
    return size_t(e.offset) < held->size() ? std::make_shared<Held>(held, size_t(e.offset)) : nullptr;
  });
  std::sort(signs.begin(), signs.end());
  auto sign = std::make_shared<std::string>(known);
  for (const std::string& s : signs) *sign += s;
  container->notes["amiga"] = sign;
  return container;
}

} // namespace

std::unique_ptr<Container> openAmiga(const std::shared_ptr<Source>& image, const std::string& kind, const AmigaDisks& others) {
  auto files = std::make_shared<Files>();
  const std::string sign = addImage(image, kind, "", *files);
  if (sign.empty()) return nullptr;
  AmigaDisks all{{"1." + kind, image}};
  all.insert(all.end(), others.begin(), others.end());
  return asGame(std::move(files), {sign}, "Amiga", "amiga", std::move(all));
}

// An Atari Jaguar's cartridge: many of its games keep their songs as tracker modules, plain or packed.
std::unique_ptr<Container> openJaguar(const std::shared_ptr<Source>& image, const std::string& kind) {
  if (!image || image->size() < 0x4000 || image->size() > (16 << 20)) return nullptr;
  uint8_t head[4] = {}, start[8] = {};
  if (!image->read(0, head, 4) || !image->read(0x400, start, 8)) return nullptr;
  // (Where the program begins stands at 0x404, behind the speed of the cartridge. Programs loaded over a cable: COFF or ABS.)
  const bool cartridge = start[0] == start[1] && start[1] == start[2] && start[2] == start[3] && start[4] == 0 && start[5] >= 0x80 && start[5] < 0xE0;
  const bool program = (kind == "cof" && head[0] == 1 && head[1] == 0x50) || (kind == "abs" && ((head[0] == 0x60 && head[1] == 0x1B) || (head[0] == 1 && head[1] == 0x50)));
  if (!(cartridge && (start[0] || kind == "j64" || kind == "jag")) && !program && kind != "j64" && kind != "jag") return nullptr;
  auto files = std::make_shared<Files>();
  Bytes b(size_t(image->size()));
  if (!image->read(0, b.data(), b.size())) return nullptr;
  char sign[16];
  std::snprintf(sign, sizeof sign, "\n%08lx", static_cast<unsigned long>(crc32(0, b.data(), uInt(b.size()))));
  files->emplace_back("disk", std::move(b));
  return asGame(std::move(files), {sign}, "Jaguar", "jaguar");
}

namespace {

// A CD's files, folder by folder, in portions no phone chokes on. The same each time: a song is opened as it was found.
std::vector<std::vector<Entry>> portions(Container& disc) {
  std::map<std::string, std::vector<Entry>> folders;
  for (const Entry& e : disc.files()) {
    if (e.size < 200 || e.size > (3 << 20) || e.path.find("/@") != std::string::npos) continue;
    const size_t at = e.path.rfind('/');
    folders[at == std::string::npos ? std::string() : e.path.substr(0, at)].push_back(e);
  }
  std::vector<std::vector<Entry>> all;
  for (auto& [folder, list] : folders) {
    std::sort(list.begin(), list.end(), [](const Entry& a, const Entry& b) { return a.path < b.path; });
    int64_t whole = 0;
    all.emplace_back();
    for (Entry& e : list) {
      if (whole && whole + e.size > (24 << 20)) all.emplace_back(), whole = 0;
      whole += e.size;
      all.back().push_back(std::move(e));
    }
  }
  return all;
}

Files portion(Container& disc, const std::vector<Entry>& list) {
  Files files;
  for (const Entry& e : list) {
    Bytes b(size_t(e.size));
    auto source = disc.open(e);
    if (source && source->read(0, b.data(), b.size())) files.emplace_back(e.path, std::move(b));
  }
  unpackAll(files);
  return files;
}

bool joinedSong(const std::string& name) {
  const std::string kind = extensionOf(name);
  return kind == "rjp" || kind == "tfmx" || kind == "mxtx";
}

} // namespace

bool amigaCd(const Container& disc) {
  if (std::strcmp(disc.format(), "Disc") != 0 || disc.files().size() > 20000) return false;
  for (const Entry& e : disc.files()) if (e.path.size() == 18 && lowerCase(e.path) == "s/startup-sequence") return true;
  return false;
}

void amigaCdFiles(Container& disc, const std::function<bool(const std::string& name, const Bytes& bytes)>& each) {
  for (const auto& list : portions(disc)) {
    Files files = portion(disc, list);
    joinSongs(files);
    for (const auto& [name, bytes] : files) if (!each(kAmigaCd + name, bytes)) return;
  }
}

Bytes amigaCdFile(Container& disc, const std::string& path) {
  const std::string name = lowerCase(path.substr(std::strlen(kAmigaCd)));  // (asked for in small letters, as names are looked up)
  if (joinedSong(name) && !disc.find(name)) {
    const size_t at = name.rfind('/');
    const std::string folder = at == std::string::npos ? std::string() : name.substr(0, at);
    for (const auto& list : portions(disc)) {
      const size_t end = list.front().path.rfind('/');
      if ((end == std::string::npos ? std::string() : lowerCase(list.front().path.substr(0, end))) != folder) continue;
      Files files = portion(disc, list);
      joinSongs(files);
      for (auto& [own, bytes] : files) if (lowerCase(own) == name) return std::move(bytes);
    }
    return {};
  }
  // (A file of the disc, or a packed piece in one: "GAME.01f3ba".)
  const Entry* file = disc.find(name);
  if (!file && name.size() > 7 && name[name.size() - 7] == '.') file = disc.find(name.substr(0, name.size() - 7));
  if (!file || file->size > (3 << 20)) return {};
  for (auto& [own, bytes] : portion(disc, {*file})) if (lowerCase(own) == name) return std::move(bytes);
  return {};
}

bool amigaDisk(const std::string& name) {
  const std::string kind = extensionOf(name);
  return kind == "adf" || kind == "adz" || kind == "ipf";
}

std::unique_ptr<Container> openAmigaDisks(const std::vector<std::pair<std::string, std::shared_ptr<Source>>>& disks) {
  auto files = std::make_shared<Files>();
  std::vector<std::string> signs;
  for (const auto& [name, image] : disks) {
    // ("Name (Europe) (Disk 1).ipf": Disk 1/)
    std::string under = name.substr(name.find_last_of('/') + 1);
    under = under.substr(0, under.rfind('.'));
    if (const size_t at = under.rfind("(Dis"); at != std::string::npos && under.find(')', at) != std::string::npos) under = under.substr(at + 1, under.find(')', at) - at - 1);
    const std::string sign = addImage(image, extensionOf(name), under + "/", *files);
    if (!sign.empty()) signs.push_back(sign);
  }
  if (signs.empty()) return nullptr;
  AmigaDisks all = disks;
  std::sort(all.begin(), all.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
  return asGame(std::move(files), std::move(signs), "Amiga", "amiga", std::move(all));
}

} // namespace gamemusic
