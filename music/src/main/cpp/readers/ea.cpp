// Electronic Arts' games: their archives (.big, .viv) and their interactive music.
//
// The music of an action game from EA is cut into pieces of a few seconds (.mus), and a list (.mpf, .map, .msb) says
// which piece may follow which, so that the game can go from calm to wild in the middle of a song. vgmstream plays the
// pieces one by one; here each song gets the places of its pieces, and the player runs them one after another.
#include "readers.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <map>
#include <memory>
#include <set>

namespace gamemusic {
namespace {

uint32_t big32(const uint8_t* p) { return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3]; }

} // namespace

void addBig(Source& file, const std::string& path, std::vector<Entry>& inside) {
  uint8_t h[16];
  if (!file.read(0, h, sizeof h)) return;
  // (The smaller kind has shorter numbers.)
  const bool small = h[0] == 0xC0 && h[1] == 0xFB, wide = h[3] == '5';  // (places of five bytes)
  const int64_t size = small ? (h[2] << 8 | h[3]) : big32(h + 12), count = small ? (h[4] << 8 | h[5]) : big32(h + 8);
  if (count < 1 || count > 200000 || size < 16 || size > (16 << 20) || size > file.size()) return;
  std::vector<uint8_t> list(size_t(std::min<int64_t>(size + 16, file.size())));
  if (!file.read(0, list.data(), list.size())) return;
  size_t at = small ? 6 : 16;
  for (int64_t i = 0; i < count; ++i) {
    const size_t head = small ? 6 : wide ? 9 : 8;
    if (at + head >= list.size()) return;
    const uint8_t* e = list.data() + at;
    const int64_t where = small ? (e[0] << 16 | e[1] << 8 | e[2]) : wide ? int64_t(big32(e)) << 8 | e[4] : int64_t(big32(e));
    const int64_t length = small ? (e[3] << 16 | e[4] << 8 | e[5]) : int64_t(big32(e + head - 4));
    const void* end = std::memchr(e + head, 0, list.size() - at - head);
    if (!end) return;
    std::string name(reinterpret_cast<const char*>(e) + head, static_cast<const char*>(end));
    at += head + name.size() + 1;
    if (name.empty() || name.size() > 200 || where + length > file.size()) continue;
    std::replace(name.begin(), name.end(), '\\', '/');
    while (!name.empty() && (name[0] == '/' || name[0] == '.')) name.erase(0, 1);
    if (length >= 0x80 && !name.empty()) inside.push_back({path + "/" + name, where, length});
  }
}

namespace {

struct Cut {
  std::vector<EaPiece> pieces;
};

// The songs of a list. After vgmstream's own reader of these lists (meta/ea_schl_map_mpf_mus.c).
std::vector<Cut> cutsOf(Source& file) {
  std::vector<Cut> songs;
  const int64_t size = std::min<int64_t>(file.size(), 4 << 20);
  uint8_t front[0x54] = {};
  if (size < 0x30 || !file.read(0, front, size_t(std::min<int64_t>(size, sizeof front)))) return songs;
  if (std::memcmp(front, "PFDx", 4) && std::memcmp(front, "xDFP", 4) && std::memcmp(front + 0x50, "PFDx", 4) && std::memcmp(front + 0x50, "xDFP", 4)) return songs;
  std::vector<uint8_t> all(static_cast<size_t>(size));
  if (!file.read(0, all.data(), all.size())) return songs;
  const uint8_t* d = all.data();
  size_t have = all.size();
  auto word = [](const uint8_t* p) { return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24; };
  // .msb: the list lies in a file with names.
  if (word(d) == 0 && word(d + 4) == 0 && word(d + 8) == 0x20 && word(d + 0x20) == 5 && have > 0x80) d += 0x50, have -= 0x50;
  const bool big = std::memcmp(d, "PFDx", 4) == 0;
  if (!big && std::memcmp(d, "xDFP", 4) != 0) return songs;
  bool good = true;
  auto u8 = [&](size_t at) -> uint32_t { return at < have ? d[at] : (good = false, 0); };
  auto u16 = [&](size_t at) -> uint32_t { return at + 2 > have ? (good = false, 0) : big ? uint32_t(d[at] << 8 | d[at + 1]) : uint32_t(d[at + 1] << 8 | d[at]); };
  auto u32 = [&](size_t at) -> uint32_t { return at + 4 > have ? (good = false, 0) : big ? big32(d + at) : word(d + at); };
  const uint32_t version = u8(4), sub = u8(5);
  if (version <= 1) {
    // (Need for Speed, SSX: one song a list.)
    const uint32_t pieces = u8(6), events = u8(7), sections = u8(0x0b);
    const size_t table = 0x0c + pieces * size_t(0x1c) + events * size_t(sections);
    Cut song;
    for (uint32_t i = 0; i < pieces; ++i) {
      const size_t at = table + i * 4;
      if (at + 4 <= have) song.pieces.push_back({int64_t(big32(d + at)), 0, 0});
    }
    if (!song.pieces.empty()) songs.push_back(std::move(song));
    return songs;
  }
  if (version < 3 || version > 5) return songs;
  const uint32_t tracks = u8(0x0d), sections = u8(0x0e), events = u8(0x0f), routers = u8(0x10), vars = u8(0x11), nodes = u16(0x12);
  if (!tracks || !nodes) return songs;
  size_t table = 0, samples = 0, end = 0;
  std::vector<uint32_t> starts;
  auto round4 = [](size_t n) { return (n + 3) & ~size_t(3); };
  if (version == 3) {
    const size_t node = u16(0x24 + (nodes - 1) * 2) * size_t(4);
    const uint32_t bits = u32(node + 4);
    const uint32_t branches = sub == 4 ? (big ? bits >> 19 & 0x1F : [&] { return big32(d + std::min(node + 4, have - 4)) >> 16 & 0x1F; }()) : u8(node + 0x0b);
    size_t at = node + 0x0c + branches * 4;
    at += round4(size_t(events) * tracks * sections) + routers * 4 + vars * 4;
    table = u32(at) * size_t(4);
    samples = table + (tracks + (sub == 4 ? 1 : 0)) * 4;
    end = sub == 4 ? u32(table + tracks * 4) * size_t(4) : have;
  } else if (version == 4) {
    const size_t node = u16(0x20 + (nodes - 1) * 2) * size_t(4);
    if (node + 8 > have) return songs;
    size_t at = node + 0x10 + (big ? big32(d + node + 4) >> 15 & 0x0F : big32(d + node + 4) >> 20 & 0x0F) * 4;
    const size_t event = u16(at + (events - 1) * 2) * size_t(4);
    if (event + 16 > have) return songs;
    at = event + 0x10 + (big ? big32(d + event + 12) >> 10 & 0x3F : big32(d + event + 12) >> 8 & 0x3F) * 0x10;
    at += routers * 4;
    table = u32(at) * size_t(4);
    samples = table + (tracks + 1) * 4;
    end = u32(table + tracks * 4) * size_t(4);
  } else {
    table = u32(0x2c), samples = u32(0x34), end = u32(0x38);
  }
  if (!good || samples >= end || end > have) return songs;
  const uint32_t pieces = uint32_t((end - samples) / 8);
  for (uint32_t i = 0; i < tracks; ++i) {
    uint32_t start = 0;
    if (version == 5) {
      start = u32(u32(table + i * 4) * size_t(4));
      if (start == 0 && i) continue;
    } else {
      const size_t at = u32(table + i * 4) * size_t(4);
      if (at < samples) return songs;
      start = uint32_t((at - samples) / 8);
    }
    if (!good || start > pieces) return {};
    starts.push_back(start);
  }
  starts.push_back(pieces);
  for (size_t i = 0; i + 1 < starts.size(); ++i) {
    if (starts[i + 1] <= starts[i]) continue;
    Cut song;
    for (uint32_t k = starts[i]; k < starts[i + 1]; ++k) {
      song.pieces.push_back({int64_t(u32(samples + k * size_t(8))) * (version == 3 ? 4 : 0x80), 0, u32(samples + k * size_t(8) + 4) / 1000.0});
    }
    songs.push_back(std::move(song));
  }
  return songs;
}

// The songs of a list of version 5 that holds many: its nodes say which piece they play, whose song it is and where they lead. Each song comes with the number
// of its track, which has a file of its own.
struct Part {
  int track = 0, song = 0;
  std::vector<EaPiece> pieces;
};
std::vector<Part> partsOf(Source& file) {
  std::vector<Part> out;
  const int64_t size = file.size();
  if (size < 0x100 || size > (4 << 20)) return out;
  std::vector<uint8_t> d(static_cast<size_t>(size));
  if (!file.read(0, d.data(), d.size())) return out;
  const bool big = std::memcmp(d.data(), "PFDx", 4) == 0;
  // (NBA Street's is an older one.)
  const bool old = d[4] == 3 && d[5] < 4;
  if ((!big && std::memcmp(d.data(), "xDFP", 4)) || (d[4] != 5 && !old)) return out;
  bool good = true;
  auto u16 = [&](size_t at) -> uint32_t { return at + 2 > d.size() ? (good = false, 0) : big ? uint32_t(d[at] << 8 | d[at + 1]) : uint32_t(d[at + 1] << 8 | d[at]); };
  auto u32 = [&](size_t at) -> uint32_t { return big ? u16(at) << 16 | u16(at + 2) : u16(at + 2) << 16 | u16(at); };
  const size_t tracks = d[0x0d], count = u16(0x12), list = old ? 0x24 : u32(0x14);
  size_t table = old ? 0 : u32(0x2c), samples = old ? 0 : u32(0x34), end = old ? d.size() : u32(0x38);
  if (old && count) {
    size_t at = u16(list + (count - 1) * 2) * size_t(4);
    if (at + 12 > d.size()) return out;
    at += 0x0c + d[at + 0x0b] * size_t(4);
    at += ((size_t(d[0x0f]) * tracks * d[0x0e] + 3) & ~size_t(3)) + d[0x10] * size_t(4) + d[0x11] * size_t(4);
    table = u32(at) * size_t(4), samples = table + tracks * 4;
  }
  if (!tracks || tracks > 32 || count < 8 || samples >= end || end > d.size()) return out;
  const size_t pieces = (end - samples) / 8;
  struct Node { size_t piece = 0; int owner = 0; std::vector<size_t> next; };
  std::vector<Node> nodes(count);
  for (size_t i = 0; i < count && good; ++i) {
    const size_t at = u16(list + i * 2) * size_t(4);
    nodes[i].piece = u16(at), nodes[i].owner = old ? int(d[big ? at + 2 : at + 3]) << 6 | std::min<int>(d[big ? at + 3 : at + 2], 63) : int(u16(at + 2) >> 5);
    if (at + 8 > d.size()) return out;
    if (old) {
      if (at + 12 > d.size()) return out;
      for (size_t k = 0; k < d[at + 0x0b]; ++k) if (const size_t to = u16(at + 0x0c + k * 4 + 2); to < count) nodes[i].next.push_back(to);
      continue;
    }
    const size_t ways = big ? big32(&d[at + 4]) >> 15 & 15 : big32(&d[at + 4]) >> 20 & 15;
    for (size_t k = 0; k < ways; ++k) if (const size_t to = u16(at + 0x10 + k * 4 + 2); to < count) nodes[i].next.push_back(to);
  }
  std::vector<size_t> first;
  for (size_t i = 0; i < tracks && good; ++i) first.push_back(old ? (std::max<size_t>(u32(table + i * 4) * size_t(4), samples) - samples) / 8 : u32(u32(table + i * 4) * size_t(4)));
  first.push_back(pieces);
  if (!good) return out;
  std::map<int, std::vector<size_t>> groups;
  for (size_t i = 0; i < count; ++i) groups[nodes[i].owner].push_back(i);
  auto lasts = [&](const std::vector<size_t>& p) { double all = 0; for (const size_t i : p) all += u32(samples + i * 8 + 4) / 1000.0; return all; };
  std::vector<std::pair<int, std::vector<size_t>>> found;
  auto put = [&](int owner, std::vector<size_t> p) { found.push_back({owner, std::move(p)}); };
  auto add = [&](int owner, const std::vector<size_t>& p) {
    Part part{owner >> 6, owner & 63, {}};
    for (const size_t i : p) part.pieces.push_back({int64_t(u32(samples + i * 8)) * (old ? 4 : 0x80), 0, u32(samples + i * 8 + 4) / 1000.0});
    out.push_back(std::move(part));
  };
  for (const auto& [owner, mine] : groups) {
    const size_t track = size_t(owner >> 6);
    if (track >= tracks) continue;
    auto takes = [&](std::vector<size_t>& p, size_t node) {
      const size_t i = nodes[node].piece;
      if (i >= first[track] && i < first[track + 1] && std::find(p.begin(), p.end(), i) == p.end()) p.push_back(i);
    };
    // From each node that no walk before came to: always on to the nearest one that hasn't been.
    std::vector<std::vector<size_t>> walks;
    std::set<size_t> been;
    std::vector<size_t> all;
    for (const size_t i : mine) takes(all, i);
    std::sort(all.begin(), all.end());
    for (const size_t from : mine) {
      if (been.count(from)) continue;
      std::set<size_t> seen = {from};
      std::vector<size_t> p;
      takes(p, from);
      for (size_t now = from;;) {
        std::vector<size_t> row = {now};
        std::set<size_t> near = {now};
        size_t next = count;
        for (size_t k = 0; k < row.size() && next == count; ++k)
          for (const size_t to : nodes[row[k]].next) {
            if (nodes[to].owner != owner || !near.insert(to).second) continue;
            if (!seen.count(to)) { next = to; break; }
            row.push_back(to);
          }
        if (next == count) break;
        seen.insert(next), takes(p, next), now = next;
      }
      been.insert(seen.begin(), seen.end());
      walks.push_back(std::move(p));
    }
    if (groups.size() >= 8) {
      // (The song's other walks are what it plays before the start and after the end. One that only ever chooses by chance: all it has.)
      const auto best = std::max_element(walks.begin(), walks.end(), [&](const auto& a, const auto& b) { return lasts(a) < lasts(b); });
      const auto& p = best == walks.end() || lasts(*best) < lasts(all) * 0.35 ? all : *best;
      if (lasts(p) >= 20) put(owner, p);
    } else {
      for (const auto& p : walks) if (lasts(p) >= 45) put(owner, p);
    }
  }
  if (found.size() < 8) return out;
  // (What three or more of them have is no part of any one song: a speaker's words, a menu's tune before the song that was asked for.)
  std::map<size_t, int> uses;
  for (const auto& [owner, p] : found) for (const size_t i : p) ++uses[i];
  for (const auto& [owner, p] : found) {
    std::vector<size_t> own;
    for (const size_t i : p) if (uses[i] < 3) own.push_back(i);
    add(owner, lasts(own) >= 20 ? own : p);
  }
  return out;
}

// What the beginning of a piece says: its length, and how many channels.
void describe(const std::vector<uint8_t>& head, EaPiece& piece, int& channels) {
  size_t i = 8;
  if (head.size() > 24 && std::memcmp(head.data() + 8, "GSTR", 4) == 0) i = 20;
  else if (head.size() > 12 && head[8] == 'P' && head[9] == 'T') i = 12;
  else return;
  uint32_t rate = 0, samples = 0;
  channels = 1;
  while (i + 2 < head.size() && head[i] != 0xFF) {
    const uint8_t what = head[i++];
    if (what >= 0xFC) continue;
    const size_t size = head[i++];
    if (size > 8 || i + size > head.size()) break;
    uint32_t value = 0;
    for (size_t k = 0; k < size; ++k) value = value << 8 | head[i + k];
    i += size;
    if (what == 0x82) channels = int(value);
    if (what == 0x84) rate = value;
    if (what == 0x85) samples = value;
  }
  if (rate >= 8000 && rate <= 48000) piece.seconds = double(samples) / rate;
}

std::string lower(std::string s) {
  for (char& c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

} // namespace

int64_t eaWalk(Source& file, int64_t at, int64_t end, EaWalk& walk, size_t most) {
  auto word = [](const uint8_t* p) { return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24; };
  int64_t last = 0;
  uint8_t h[8];
  while (walk.pieces.size() < most && at + 16 < end && file.read(at, h, 8) && std::memcmp(h, "SCHl", 4) == 0) {
    EaPiece piece{at, 0, 0};
    std::vector<uint8_t> head(std::min<uint32_t>(word(h + 4), 0x200));
    if (head.size() < 16 || !file.read(at, head.data(), head.size())) break;
    int channels = 0;
    describe(head, piece, channels);
    int64_t to = at + word(h + 4);
    bool whole = false;
    for (int blocks = 0; blocks < 400000 && to + 8 <= end && file.read(to, h, 8); ++blocks) {
      uint32_t size = word(h + 4);
      if (size > 0xF00000) size = big32(h + 4);
      if (h[0] != 'S' || size < 8 || size > 0xF00000) break;
      to += size;
      if (std::memcmp(h, "SCEl", 4) == 0) {
        whole = true;
        break;
      }
    }
    if (!whole) break;
    piece.size = to - at;
    if (walk.pieces.empty()) walk.channels = channels;
    walk.pieces.push_back(piece);
    last = to;
    // The next one begins at some round place.
    at = -1;
    for (const int64_t round : {4, 16, 64, 128, 256, 2048}) {
      const int64_t next = (to + round - 1) / round * round;
      if (next + 8 < end && file.read(next, h, 8) && std::memcmp(h, "SCHl", 4) == 0) {
        at = next;
        break;
      }
    }
    if (at < 0) break;
  }
  return last;
}

bool eaList(const std::string& path) {
  for (const char* k : {".mus", ".mpf", ".map", ".msb", ".msx", ".lin"}) if (hasSuffix(path, k)) return true;
  return false;
}

std::vector<EaSong> eaParts(Container& container, const std::string& list) {
  std::vector<EaSong> songs;
  const Entry* entry = hasSuffix(list, ".mpf") ? container.find(list) : nullptr;
  auto source = entry ? container.open(*entry) : nullptr;
  if (!source) return songs;
  const auto parts = partsOf(*source);
  if (parts.empty()) return songs;
  // Each track's file is the one near in which its pieces begin where they should.
  const size_t slash = list.find_last_of('/') + 1;
  std::vector<std::pair<const Entry*, std::shared_ptr<Source>>> near;
  for (const Entry& e : container.files()) {
    if (e.path.size() < slash || e.path.compare(0, slash, list, 0, slash) || e.path.find('/', slash) != std::string::npos) continue;
    // (Where each song has a list of its own, such parts are parts of one.)
    if (hasSuffix(e.path, ".mpf") && e.path != entry->path) return songs;
    if (!hasSuffix(e.path, ".mus")) continue;
    if (auto file = container.open(e)) near.push_back({&e, file});
  }
  std::map<int, std::vector<int64_t>> places;
  for (const Part& p : parts) for (const EaPiece& x : p.pieces) places[p.track].push_back(x.offset);
  std::map<int, size_t> files;
  for (auto& [track, all] : places) {
    std::sort(all.begin(), all.end()), all.erase(std::unique(all.begin(), all.end()), all.end());
    size_t best = 0;
    for (size_t i = 0; i < near.size(); ++i) {
      size_t hits = 0;
      for (const int64_t at : all) {
        uint8_t h[4];
        hits += at + 4 <= near[i].second->size() && near[i].second->read(at, h, 4) && std::memcmp(h, "SCHl", 4) == 0;
      }
      if (hits > best && hits * 10 >= all.size() * 9) best = hits, files[track] = i;
    }
  }
  for (const Part& p : parts) {
    const auto it = files.find(p.track);
    EaSong song;
    if (it != files.end()) {
      const auto& [named, file] = near[it->second];
      song.file = named->path, song.number = p.song;
      for (EaPiece x : p.pieces) {
        uint8_t h[4];
        if (!file->read(x.offset, h, 4) || std::memcmp(h, "SCHl", 4)) continue;
        EaWalk walk;
        const int64_t last = eaWalk(*file, x.offset, file->size(), walk, 1);
        x.size = last - x.offset;
        if (x.size >= 0x80) song.pieces.push_back(x);
      }
    }
    // (Also an empty one keeps its number.)
    songs.push_back(std::move(song));
  }
  return songs;
}

std::vector<EaSong> eaSongs(Container& container, const std::string& list) {
  std::vector<EaSong> songs;
  const Entry* entry = container.find(list);
  auto source = entry ? container.open(*entry) : nullptr;
  if (!source) return songs;
  if (hasSuffix(list, ".mus")) {
    // (A list of its own may stand in front.)
    std::vector<uint8_t> head(size_t(std::min<int64_t>(0x2000, source->size())));
    if (!source->read(0, head.data(), head.size())) return songs;
    int64_t at = 0;
    while (at + 8 < int64_t(head.size()) && std::memcmp(head.data() + at, "SCHl", 4) != 0) at += 4;
    EaWalk walk;
    if (eaWalk(*source, at, source->size(), walk)) songs.push_back({entry->path, std::move(walk.pieces)});
    return songs;
  }
  auto cuts = cutsOf(*source);
  if (cuts.empty()) return songs;
  // The file with the pieces: of the same name, or of the names EA gave such pairs, or the only one near.
  const size_t slash = list.find_last_of('/') + 1;
  const std::string folder = list.substr(0, slash), name = list.substr(slash, list.rfind('.') - slash);
  std::vector<std::string> names = {folder + name + ".mus", folder + name + "_main.mus", folder + name + "0.mus", folder + "main.mus"};
  uint8_t said[0x21] = {};
  if ((hasSuffix(list, ".msb") || hasSuffix(list, ".msx")) && source->read(0x30, said, 0x20)) names.insert(names.begin(), folder + reinterpret_cast<const char*>(said));
  if (const size_t at = lower(name).find("mus_ctrl"); at != std::string::npos) names.push_back(folder + name.substr(0, at) + "mus_str.mus");
  std::string only;
  int near = 0;
  for (const Entry& e : container.files()) {
    if (!hasSuffix(e.path, ".mus") || e.path.size() < slash || e.path.compare(0, slash, folder) || e.path.find('/', slash) != std::string::npos) continue;
    only = e.path, ++near;
  }
  if (near == 1) names.push_back(only);
  for (const std::string& file : names) {
    const Entry* found = container.find(file);
    auto sound = found ? container.open(*found) : nullptr;
    if (!sound) continue;
    std::vector<int64_t> places;
    for (const Cut& c : cuts) for (const EaPiece& p : c.pieces) places.push_back(p.offset);
    places.push_back(sound->size());
    std::sort(places.begin(), places.end());
    for (Cut& c : cuts) {
      EaSong song{found->path, {}};
      for (EaPiece p : c.pieces) {
        uint8_t head[4];
        // (A piece listed twice in a row is played once.)
        if (!song.pieces.empty() && song.pieces.back().offset == p.offset) continue;
        if (p.offset < 0 || !sound->read(p.offset, head, 4) || std::memcmp(head, "SCHl", 4)) continue;
        p.size = *std::upper_bound(places.begin(), places.end() - 1, p.offset) - p.offset;
        if (p.size >= 0x80) song.pieces.push_back(p);
      }
      if (!song.pieces.empty()) songs.push_back(std::move(song));
    }
    if (!songs.empty()) break;
  }
  return songs;
}

} // namespace gamemusic
