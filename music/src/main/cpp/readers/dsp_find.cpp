// Nintendo's 4-bit sound (GameCube, Wii) inside a game's own data files. Every sound comes with 16 numbers of its own, eight
// filters of two; they give it away wherever they lie: a filter must not run away, and real ones lean on the last sample.
#include <set>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <string>
#include <vector>

#include <zlib.h>

#include "../gamemusic/internal.h"
#include "readers.h"

namespace gamemusic {

namespace {

int16_t s16(const uint8_t* p) { return int16_t(p[0] << 8 | p[1]); }

// Eight filters, `a` and `b` of each `step` bytes apart (4: one after the other; 2 with the second half behind the first).
bool filters(const uint8_t* p, bool split) {
  int leaning = 0, most = 0;
  int16_t first[8];
  for (int i = 0; i < 8; ++i) {
    const int a = s16(p + (split ? i * 2 : i * 4)), b = s16(p + (split ? 16 + i * 2 : i * 4 + 2));
    if (b <= -2300 || b >= 2048 || a >= 2150 - b || a <= -2150 + b) return false;
    leaning += a >= 900 && b <= -150;
    most = std::max(most, a);
    first[i] = int16_t(a);
  }
  if (leaning < 3 || most < 1500) return false;
  std::sort(first, first + 8);
  return std::unique(first, first + 8) - first >= 4;
}

// One channel's head as Nintendo's own tool writes it: samples, nibbles, rate, goes round, 0, from and to (in nibbles), where it begins, the filters.
struct Side {
  int64_t at = 0;  // of the head
  uint32_t samples = 0, nibbles = 0, rate = 0, from = 0, to = 0;
  bool loops = false;
  uint8_t first = 0;  // the first byte of its sound
};

int64_t samplesIn(int64_t nibbles) { return nibbles / 16 * 14 + std::max<int64_t>(0, nibbles % 16 - 2); }

bool sideAt(const uint8_t* h, Side& s) {
  s.samples = be32(h), s.nibbles = be32(h + 4), s.rate = be32(h + 8);
  if (s.samples < 2000 || s.samples > (200u << 20) || s.rate < 7000 || s.rate > 48000) return false;
  const int64_t need = int64_t(s.samples) / 14 * 16 + (s.samples % 14 ? s.samples % 14 + 2 : 0);
  if (s.nibbles < need - 2 || s.nibbles > need + 34) return false;
  if (h[12] || h[13] > 1 || h[14] || h[15]) return false;
  s.loops = h[13] == 1, s.from = be32(h + 16), s.to = be32(h + 20);
  if (s.loops && (s.from >= s.to || s.to > s.nibbles + 16)) return false;
  int none = 0;
  for (int i = 0; i < 16; ++i) none += !h[28 + i * 2] && !h[29 + i * 2];
  s.first = h[0x3F];
  return none < 10;
}

// A piece of one channel, decoded: how restless it is beside its loudness, as a logarithm. With another channel's filters, or its frames in between, it is more so.
// Nothing to hear: above 50.
double restless(const uint8_t* sound, size_t frames, const int16_t* f) {
  int a = 0, b = 0, clipped = 0;
  double moves = 0, loud = 0;
  for (size_t k = 0; k < frames; ++k, sound += 8) {
    const int c1 = f[(sound[0] >> 4 & 7) * 2], c2 = f[(sound[0] >> 4 & 7) * 2 + 1], scale = 1 << (sound[0] & 15);
    for (int i = 0; i < 14; ++i) {
      int n = sound[1 + i / 2];
      n = i & 1 ? n & 15 : n >> 4;
      if (n > 7) n -= 16;
      const int64_t v = (int64_t(n) * scale * 2048 + 1024 + int64_t(c1) * a + int64_t(c2) * b) >> 11;
      const int now = int(std::clamp<int64_t>(v, -32768, 32767));
      clipped += v != now, moves += std::abs(now - a), loud += std::abs(now);
      b = a, a = now;
    }
  }
  const double count = double(frames) * 14;
  return loud / count < 20 ? 99 : std::log(moves / loud + 8.0 * clipped / count + 0.01);
}

// The turns two channels take from `at` on, each channel `each` bytes and the right one's sound beginning with the byte `second`: small pieces from all over the
// song are heard for every way, the calmest way is it. What each way is worth goes to `worth`; a way is a number of bytes, or if below 0 the whole side, rounded up
// to so many. (The songs of one file decide together: every one alone can be wrong.)
void turns(Source& file, int64_t at, int64_t each, const int16_t* left, const int16_t* right, uint8_t second, std::map<int, double>& ways) {
  constexpr int kFrames = 48;
  const int64_t room = std::min(each * 2 + 0x20000, file.size() - at);
  if (each < 0x2000 || room < each || room > (int64_t(96) << 20)) return;
  std::vector<uint8_t> all(static_cast<size_t>(room));
  if (!file.read(at, all.data(), all.size())) return;
  std::vector<int> blocks{8, 0x10, 0x20, 0x40, 0x80};
  for (int b = 0x100; b <= 0x40000 && b < each; b *= 2) blocks.push_back(b), blocks.push_back(b + b / 2);
  for (const int unit : {8, 0x10, 0x20, 0x40, 0x80, 0x100, 0x200, 0x800, 0x1000, 0x2000, 0x8000}) blocks.push_back(-unit);
  std::vector<std::pair<double, int>> worth;
  for (const int way : blocks) {
    const int64_t block = way > 0 ? way : (each - way - 1) / -way * -way;
    uint32_t dice = 12345;
    double sum = 0;
    int count = 0;
    for (int i = 0; i < 160; ++i) {
      dice = dice * 1103515245 + 12345;
      const int64_t from = int64_t((dice >> 8) % uint32_t((each - kFrames * 8) / 8)) * 8;
      for (int c = 0; c < 2; ++c) {
        uint8_t one[kFrames * 8];
        bool there = true;
        for (int k = 0; k < kFrames && there; ++k) {
          const int64_t p = from + k * 8, place = (p / block * 2 + c) * block + p % block;
          if (!(there = place + 8 <= room)) break;
          std::memcpy(one + k * 8, all.data() + place, 8);
        }
        const double r = there ? restless(one, kFrames, c ? right : left) : 99;
        if (r < 50) sum += r, ++count;
      }
    }
    if (count < 20) continue;
    const bool named = second && block < room && all[size_t(block)] == second;
    worth.push_back({sum / count - (named ? 0.04 : 0), way});
  }
  if (worth.size() < 8) return;
  std::sort(worth.begin(), worth.end());
  if (std::getenv("DSPSAY")) for (const auto& [w, b] : worth) std::fprintf(stderr, "    turns of %x: %.4f\n", b, w);
  // (Beside the middle one; the bigger the turns, the more chance there is in it.)
  const double middle = worth[worth.size() / 2].first;
  for (const auto& [w, b] : worth) ways[b] += w - middle + (b < 0 || b >= 0x1000 ? 0.02 : 0);
}

// Do these filters belong to this sound (one channel, one piece after the other)? With the filters in another order it must be more restless.
bool belongs(Source& file, int64_t at, int64_t each, const int16_t* f) {
  constexpr int kFrames = 48;
  if (each < 0x1000) return false;
  int16_t other[16];
  for (int i = 0; i < 16; ++i) other[i] = f[(i + 6) & 15];
  uint32_t dice = 4321;
  double apart = 0;
  int count = 0;
  for (int i = 0; i < 60; ++i) {
    dice = dice * 1103515245 + 12345;
    uint8_t one[kFrames * 8];
    if (!file.read(at + int64_t((dice >> 8) % uint32_t((each - kFrames * 8) / 8)) * 8, one, sizeof one)) continue;
    const double a = restless(one, kFrames, f), b = restless(one, kFrames, other);
    if (a < 50 && b < 50) apart += b - a, ++count;
  }
  if (std::getenv("DSPSAY")) std::fprintf(stderr, "    belongs %llx: %.3f of %d\n", static_cast<long long>(at), count ? apart / count : 0, count);
  return count >= 8 && apart / count > 0.08;
}

int64_t turnOf(int way, int64_t each) { return way > 0 ? way : way < 0 ? (each - way - 1) / -way * -way : 0; }

int bestWay(const std::map<int, double>& ways) {
  const auto it = std::min_element(ways.begin(), ways.end(), [](const auto& a, const auto& b) { return a.second < b.second; });
  return it == ways.end() ? 0 : it->first;
}

} // namespace

// Heavy Iron Studios (SpongeBob SquarePants: Battle for Bikini Bottom, Scooby-Doo! Night of 100 Frights, The Incredibles): a level is an archive of parts
// (four letters, a length, high byte first). "AHDR" is a file: its number, kind, place and size, and in "ADBG" its name. The sounds are "SND " and the long
// ones "SNDS"; their heads are all in one "SNDI": how many of each (0, 8, 12), then from 16 on Nintendo's head and the sound's number, 100 bytes each.
bool heavyIron(Container& disc, const Entry& entry, std::vector<Track>& tracks) {
  auto file = disc.open(entry);
  uint8_t top[8];
  if (!file || !file->read(0, top, sizeof top) || std::memcmp(top, "HIPA", 4) != 0) return false;
  struct Part { int64_t at, size; std::string name; bool lasting; };
  std::map<uint32_t, Part> parts;
  int64_t heads = -1, room = 0;
  std::vector<std::pair<int64_t, int64_t>> stack{{0, file->size()}};
  int looks = 0;
  while (!stack.empty() && ++looks < 400000) {
    auto& [at, end] = stack.back();
    uint8_t h[8];
    if (at + 8 > end || !file->read(at, h, sizeof h)) { stack.pop_back(); continue; }
    const int64_t size = be32(h + 4), body = at + 8;
    if (size > end - body) { stack.pop_back(); continue; }
    at = body + size + (size & 1);
    if (!std::memcmp(h, "PACK", 4) || !std::memcmp(h, "DICT", 4) || !std::memcmp(h, "ATOC", 4)) { stack.push_back({body, body + size}); continue; }
    if (std::memcmp(h, "AHDR", 4) != 0 || size < 24) continue;
    std::vector<uint8_t> b(size_t(std::min<int64_t>(size, 200)));
    if (!file->read(body, b.data(), b.size())) continue;
    const int64_t place = be32(&b[8]), bytes = be32(&b[12]);
    if (!std::memcmp(&b[4], "SNDI", 4)) heads = place, room = bytes;
    if (std::memcmp(&b[4], "SND", 3) != 0 || place + bytes > file->size()) continue;
    std::string name;
    if (b.size() > 37 && !std::memcmp(&b[24], "ADBG", 4)) name = std::string(reinterpret_cast<const char*>(&b[36]), strnlen(reinterpret_cast<const char*>(&b[36]), b.size() - 36));
    parts[be32(b.data())] = {place, bytes, name, b[7] == 'S'};
  }
  uint8_t counts[16];
  if (heads < 0 || !file->read(heads, counts, sizeof counts)) return false;
  // (The earliest game counts no third kind: its heads begin at 12.)
  const int64_t two = int64_t(be32(counts)) + be32(counts + 8), first = 12 + two * 100 == room ? 12 : 16, many = first == 12 ? two : two + be32(counts + 12);
  if (many < 1 || first + many * 100 > room) return false;
  std::vector<uint8_t> list(size_t(many) * 100);
  if (!file->read(heads + first, list.data(), list.size())) return false;
  struct Sound { Part part; Side side; };
  std::map<std::string, Sound> named;
  for (int64_t i = 0; i < many; ++i) {
    Side s;
    const auto part = parts.find(be32(&list[size_t(i) * 100 + 96]));
    if (part == parts.end() || !sideAt(&list[size_t(i) * 100], s) || (int64_t(s.nibbles) + 1) / 2 > part->second.size + 32) continue;
    s.at = heads + first + i * 100;
    std::string key = part->second.name;
    if (key.empty() || named.count(key)) key += "~" + std::to_string(i);
    named[key] = {part->second, s};
  }
  // (The archive with the game's songs also has some that are only called after their level.)
  const auto lasts = [](const Sound& s, double least) { return s.part.lasting && double(s.side.samples) / s.side.rate >= least; };
  const bool songs = std::any_of(named.begin(), named.end(), [](const auto& n) { return lowerCase(n.first).rfind("music", 0) == 0; }) ||
                     std::count_if(named.begin(), named.end(), [&](const auto& n) { return lasts(n.second, 60); }) >= 6;
  const size_t before = tracks.size();
  for (const auto& [key, sound] : named) {
    const Side& s = sound.side;
    if (!sound.part.lasting && double(s.samples) / s.rate < 8) continue;
    RawSound r;
    r.codec = 'd', r.rate = int(s.rate), r.count = s.samples, r.offset = sound.part.at, r.size = std::min<int64_t>(sound.part.size, (int64_t(s.nibbles) + 1) / 2), r.coefAt = s.at + 28;
    if (s.loops) r.loopStart = samplesIn(s.from), r.loopEnd = std::min<int64_t>(s.samples, samplesIn(s.to) + 1);
    // ("music_l" and "music_r" are one song.)
    std::string title = sound.part.name;
    if (title.size() > 2 && title[title.size() - 2] == '_' && (title.back() | 32) == 'r') {
      std::string left = key;
      left.back() = char(left.back() - ('r' - 'l'));
      if (const auto l = named.find(left); l != named.end() && l->second.side.samples == s.samples && l->second.part.at < sound.part.at) continue;
    }
    if (title.size() > 2 && title[title.size() - 2] == '_' && (title.back() | 32) == 'l') {
      std::string right = key;
      right.back() = char(right.back() + ('r' - 'l'));
      if (const auto other = named.find(right); other != named.end() && other->second.side.samples == s.samples && other->second.part.at > r.offset) {
        r.channels = 2, r.block = int(other->second.part.at - r.offset), r.size = r.block + r.size, r.coefStep = int(other->second.side.at - s.at);
        title.resize(title.size() - 2);
      }
    }
    for (const char* end : {"-L", " loop"}) if (hasSuffix(title, end)) title.resize(title.size() - std::strlen(end));
    tracks.push_back(rawTrack(entry.path, r, title.empty() ? titled(entry.path) + " " + std::to_string(tracks.size() - before + 1) : title));
    tracks.back().about = (songs && double(s.samples) / s.rate >= 40 ? "music/" : "") + tracks.back().title;
  }
  return tracks.size() > before;
}

// Artificial Mind & Movement (Teen Titans, Ed, Edd n Eddy, The Ant Bully, Monster House, Happy Feet): a level's folder has its songs as "x.str", bare sound in
// turns of 0x3200 bytes; what they need is in the level's own file, "folder/folder.gc" or packed in pieces as ".cp" (a length, then zlib). Every record
// there begins with the same four bytes as the file, a number and an id (0x5A.. for these), then the name; further on, for each channel, 0x4C bytes: the
// filters, where it begins, 0, 2, nibbles, samples, nibbles, rate.
std::shared_ptr<std::vector<uint8_t>> levelFile(Container& disc, const std::string& folder) {
  const std::string own = folder.substr(folder.rfind('/') + 1);
  std::shared_ptr<std::vector<uint8_t>> level;
  {
    std::lock_guard lock(disc.noteLock);
    auto& note = disc.notes["level " + folder];
    if (!note) {
      auto bytes = std::make_shared<std::vector<uint8_t>>();
      for (const char* kind : {".gc", ".cp"}) {
        const Entry* e = disc.find(folder + "/" + own + kind);
        auto file = e && e->size < 64 << 20 ? disc.open(*e) : nullptr;
        if (!file) continue;
        std::vector<uint8_t> raw(static_cast<size_t>(file->size()));
        if (raw.size() < 64 || !file->read(0, raw.data(), raw.size())) continue;
        if (raw[4] != 0x78) { *bytes = std::move(raw); break; }
        for (size_t at = 0; at + 6 < raw.size() && raw[at + 4] == 0x78;) {
          const size_t size = be32(&raw[at]);
          if (!size || at + 4 + size > raw.size()) break;
          const size_t had = bytes->size();
          bytes->resize(had + (1 << 20));
          uLongf got = 1 << 20;
          if (uncompress(bytes->data() + had, &got, &raw[at + 4], uLong(size)) != Z_OK) got = 0;
          bytes->resize(had + got);
          if (!got) break;
          at += 4 + size;
        }
        break;
      }
      note = bytes;
    }
    level = std::static_pointer_cast<std::vector<uint8_t>>(note);
  }
  return level;
}

// Where the record of that name and kind of id begins (its name; in front of it the file's four bytes, a number, the id). 0: none.
size_t levelRecord(const std::vector<uint8_t>& w, const std::string& name, uint8_t id, size_t from = 12) {
  const std::string looked = lowerCase(name) + '\0';
  if (w.size() < 0x200 || w[0] != 3) return 0;
  for (size_t k = from; k + 0x200 < w.size(); k += 4) {
    if (w[k - 4] == id && !std::memcmp(&w[k - 12], w.data(), 4) && lowerCase(std::string(reinterpret_cast<const char*>(&w[k]), looked.size())) == looked) return k;
  }
  return 0;
}

std::string inNumbers(const uint8_t* bytes, size_t count) {
  std::string text;
  char hex[3];
  for (size_t i = 0; i < count; ++i) std::snprintf(hex, sizeof hex, "%02x", bytes[i]), text += hex;
  return text;
}

bool levelSong(Container& disc, const Entry& entry, std::vector<Track>& tracks) {
  constexpr int64_t kTurn = 0x3200;
  const size_t slash = entry.path.rfind('/');
  if (entry.size < 300 << 10 || slash == std::string::npos || entry.path.size() - slash < 6) return false;
  const std::string folder = entry.path.substr(0, slash), name = entry.path.substr(slash + 1, entry.path.size() - slash - 5);
  const auto level = levelFile(disc, folder);
  const auto& w = *level;
  auto file = disc.open(entry);
  for (size_t k = levelRecord(w, name, 0x5A); file && k; k = levelRecord(w, name, 0x5A, k + 4)) {
    for (size_t at = k + 0x60; at < k + 0x140; at += 4) {
      const int64_t samples = be32(&w[at]), nibbles = be32(&w[at + 4]), rate = be32(&w[at + 8]);
      if (samples < 50000 || rate < 8000 || rate > 48000 || nibbles < samples * 8 / 7 || nibbles > samples * 8 / 7 + 64 || std::memcmp(&w[at], &w[at + 0x4C], 12) != 0) continue;
      uint8_t left = 0, right = 0;
      if (!file->read(0, &left, 1) || !file->read(kTurn, &right, 1) || left != w[at - 0xD] || right != w[at + 0x4C - 0xD]) return false;
      const std::string title = titled(entry.path);
      // (The same song lies in every level that has it.)
      for (const Track& t : tracks) if (t.title == title && t.samples == samples) return false;
      RawSound r;
      r.codec = 'd', r.channels = 2, r.rate = int(rate), r.block = int(kTurn), r.offset = 0, r.count = samples, r.size = file->size(), r.coefAt = 0, r.coefStep = 32;
      r.beside = "=" + inNumbers(&w[at - 0x30], 32) + inNumbers(&w[at + 0x4C - 0x30], 32);
      tracks.push_back(rawTrack(entry.path, r, title));
      tracks.back().about = (lowerCase(name).rfind("mu", 0) == 0 ? "music/" : "sounds/") + title;
      return true;
    }
  }
  return false;
}

// The same makers' "x.the": a tune in several layers (calm, busier, fight), which the game blends. All the left sides, then all the right ones, in the same turns.
// The record (id 0x32..) has at 0x6C how many, at 0x74 where they begin (from 0x10 in front of the name); a layer is 0xB0 bytes: at 0x18 the filters, at 0x38
// its first byte, at 0x44 nibbles, samples, nibbles, rate.
bool levelLayers(Container& disc, const Entry& entry, std::vector<Track>& tracks) {
  constexpr int64_t kTurn = 0x3200;
  const size_t slash = entry.path.rfind('/');
  if (slash == std::string::npos || entry.path.size() - slash < 6) return false;
  const std::string name = entry.path.substr(slash + 1, entry.path.size() - slash - 5);
  const auto level = levelFile(disc, entry.path.substr(0, slash));
  const auto& w = *level;
  const size_t k = levelRecord(w, name, 0x32);
  auto file = disc.open(entry);
  if (!k || !file) return false;
  const size_t many = be32(&w[k + 0x6C]), first = k - 0x10 + be32(&w[k + 0x74]);
  if (many < 2 || many > 24 || many % 2 || first + many * 0xB0 > w.size()) return false;
  const int64_t each = file->size() / int64_t(many);
  const size_t before = tracks.size();
  for (size_t i = 0; i < many / 2; ++i) {
    const uint8_t *l = &w[first + i * 0xB0], *t = l + many / 2 * 0xB0;
    const int64_t samples = be32(l + 0x48), nibbles = be32(l + 0x44), rate = be32(l + 0x50);
    uint8_t begins[2] = {};
    const int64_t turn = std::min(kTurn, each);
    if (rate < 8000 || rate > 48000 || samples < rate || nibbles / 2 > each || !file->read(int64_t(i) * turn, begins, 1) || !file->read(int64_t(i + many / 2) * turn, begins + 1, 1) || begins[0] != l[0x3B] || begins[1] != t[0x3B]) continue;
    RawSound r;
    r.codec = 'l', r.channels = 2, r.rate = int(rate), r.block = int(kTurn), r.offset = 0, r.size = file->size(), r.count = samples, r.period = each, r.skip = int64_t(many) * 10000 + int64_t(i) * 100 + int64_t(i + many / 2), r.coefAt = 0, r.coefStep = 32;
    r.beside = "=" + inNumbers(l + 0x18, 32) + inNumbers(t + 0x18, 32);
    const std::string title = titled(entry.path) + (many > 2 ? " " + std::to_string(i + 1) : "");
    if (std::any_of(tracks.begin(), tracks.end(), [&](const Track& o) { return o.title == title && o.samples == samples; })) continue;
    tracks.push_back(rawTrack(entry.path, r, title));
    tracks.back().about = "music/" + title;
  }
  return tracks.size() > before;
}

// Capcom (Viewtiful Joe, P.N. 03): a scene's songs one after the other in "x.sbb", their heads in "x.bkr": how many, where the list of places begins (they
// count from there). A head: 4 with 1 for "goes round", samples, nibbles, rate, where it begins, from and to (nibbles), the place in the other file; then each
// channel's filters, the eight first ones before the eight second ones. Two channels, in turns.
// Resident Evil 4 keeps the lists of its two files in "bio4str.hed": where each list begins; in a list the third number tells where the places end. Its second
// file is the sound of the scenes.
bool capcomLists(Container& disc, const Entry& entry, std::vector<Track>& tracks) {
  const std::string folder = entry.path.substr(0, entry.path.rfind('/') + 1), name = lowerCase(entry.path.substr(folder.size()));
  const Entry* list = disc.find(folder + "bio4str.hed");
  const bool scenes = name == "bio4evt.sbb";
  auto heads = list ? disc.open(*list) : nullptr;
  auto file = disc.open(entry);
  uint8_t top[16];
  if (!heads || !file || (name != "bio4bgm.sbb" && !scenes) || !heads->read(scenes ? 4 : 0, top, 4)) return false;
  const int64_t start = be32(top);
  if (start < 8 || start > heads->size() - 16 || !heads->read(start, top, 16)) return false;
  const int64_t many = be32(top), base = start + be32(top + 4);
  if (many < 1 || many > 1000) return false;
  const size_t before = tracks.size();
  for (int64_t i = 0; i < many; ++i) {
    uint8_t p[4], h[0x60];
    if (!heads->read(base + i * 4, p, 4) || !be32(p) || !heads->read(base + be32(p), h, sizeof h)) continue;
    const int64_t samples = be32(h + 4), nibbles = be32(h + 8), rate = be32(h + 12), channels = be32(h + 16), bytes = (nibbles + 1) / 2;
    if (!samples || rate < 8000 || rate > 48000 || channels != 2 || nibbles < samples || nibbles > samples * 8 / 7 + 64) continue;
    RawSound r;
    r.codec = 'd', r.channels = 2, r.rate = int(rate), r.count = samples, r.offset = be32(h + 28), r.coefAt = 0, r.coefStep = 32, r.block = 0x2000;
    r.size = std::min((bytes + r.block - 1) / r.block * r.block * 2, file->size() - r.offset);
    if (r.size <= 0) continue;
    // (The filters' first numbers come before all the second ones.)
    uint8_t pairs[64];
    for (size_t c = 0; c < 2; ++c) for (size_t k = 0; k < 8; ++k) std::memcpy(pairs + c * 32 + k * 4, h + 32 + c * 32 + k * 2, 2), std::memcpy(pairs + c * 32 + k * 4 + 2, h + 48 + c * 32 + k * 2, 2);
    r.beside = "=" + inNumbers(pairs, 64);
    if (h[3] & 4) r.loopStart = samplesIn(be32(h + 20)), r.loopEnd = std::min(samples, samplesIn(be32(h + 24)) + 1);
    const std::string title = (scenes ? "Scene " : "Song ") + std::to_string(i + 1);
    tracks.push_back(rawTrack(entry.path, r, title));
    tracks.back().about = (scenes ? "sounds/" : "music/") + title;
  }
  return tracks.size() > before;
}
bool capcomBank(Container& disc, const Entry& entry, std::vector<Track>& tracks) {
  if (capcomLists(disc, entry, tracks)) return true;
  const Entry* list = disc.find(entry.path.substr(0, entry.path.size() - 3) + "bkr");
  auto heads = list ? disc.open(*list) : nullptr;
  auto file = disc.open(entry);
  uint8_t top[12];
  if (!heads || !file || !heads->read(0, top, sizeof top)) return false;
  const int64_t many = be32(top), base = be32(top + 4);
  if (many < 1 || many > 500 || base < 12 || base + many * 4 > heads->size()) return false;
  const size_t before = tracks.size();
  for (int64_t i = 0; i < many; ++i) {
    uint8_t p[4], h[0x60];
    if (!heads->read(base + i * 4, p, 4) || !heads->read(base + be32(p), h, sizeof h)) continue;
    const int64_t at = base + be32(p), samples = be32(h + 4), nibbles = be32(h + 8), rate = be32(h + 12), bytes = (nibbles + 1) / 2;
    if (!samples || rate < 8000 || rate > 48000 || nibbles < samples || nibbles > samples * 8 / 7 + 64) continue;
    RawSound r;
    r.codec = 'd', r.channels = 2, r.rate = int(rate), r.count = samples, r.offset = be32(h + 28), r.coefAt = at + 32, r.coefStep = 32, r.halves = true, r.beside = "bkr";
    r.block = 0x2000, r.size = std::min((bytes + r.block - 1) / r.block * r.block * 2, file->size() - r.offset);
    if (r.size <= 0) continue;
    if (h[3] & 4) r.loopStart = samplesIn(be32(h + 20)), r.loopEnd = std::min(samples, samplesIn(be32(h + 24)) + 1);
    tracks.push_back(rawTrack(entry.path, r, titled(entry.path) + " " + std::to_string(i + 1)));
  }
  return tracks.size() > before;
}

// Resident Evil 2: whether it loops, how many numbers, where the loop begins and ends (in numbers), then from 0x20 plain 16-bit sound, high byte first, the whole
// left side and then the whole right side, at 32,000 a second (the first round of each loop begins just below four seconds in, 128,000 samples).
bool capcomPcm(Container& disc, const Entry& entry, std::vector<Track>& tracks) {
  auto file = disc.open(entry);
  uint8_t h[32];
  if (!file || file->size() < 32 * 1024 || !file->read(0, h, sizeof h)) return false;
  const int64_t loops = le32(h), values = (file->size() - 32) / 2, from = le32(h + 8), to = loops ? le32(h + 12) : le32(h + 12) / 2;
  const std::string path = lowerCase(entry.path);
  // (Without a loop: 0, 0, how many bytes, how many of them sound.)
  if (loops > 1 || values % 2 || (loops ? int64_t(le32(h + 4)) != values || from >= to || int64_t(le32(h + 20)) != to : le32(h + 4) != 0 || from != values * 2) || to > values || to < 1000 || le32(h + 24) || le32(h + 28) ||
      path.find("/bgm/") == std::string::npos) return false;
  RawSound r;
  r.codec = 'b', r.channels = 2, r.rate = 32000, r.block = int(values), r.offset = 32, r.size = values * 2, r.count = to / 2;
  if (loops) r.loopStart = from / 2, r.loopEnd = to / 2;
  tracks.push_back(rawTrack(entry.path, r, titled(entry.path)));
  return true;
}

// Harry Potter and the Sorcerer's Stone: 1, 0, then for each side samples twice, 0, rate, samples doubled, bytes, filters (0x54 bytes in all, from 4); the sound
// from 0xAC in turns of 16 bytes.
bool knowWonder(Container& disc, const Entry& entry, std::vector<Track>& tracks) {
  auto file = disc.open(entry);
  uint8_t h[0xAC];
  if (!file || !file->read(0, h, sizeof h) || be32(h) != 1 || be32(h + 4) != 0) return false;
  const int64_t samples = be32(h + 8), rate = be32(h + 20), bytes = be32(h + 28);
  if (be32(h + 12) != samples || be32(h + 0x5C) != samples || rate < 8000 || rate > 48000 || bytes * 2 + 0xAC != file->size() || samples / 14 * 8 > bytes) return false;
  RawSound r;
  r.codec = 'd', r.channels = 2, r.rate = int(rate), r.count = samples, r.offset = 0xAC, r.size = bytes * 2, r.block = 16, r.coefAt = 0x20, r.coefStep = 0x54;
  tracks.push_back(rawTrack(entry.path, r, titled(entry.path)));
  return true;
}

// VIS (Tom and Jerry in War of the Whiskers, The Powerpuff Girls: Relish Rampage): "x.gmb" is the sound, "x.gmh" what it is made of: "HMG", 1, how many pieces,
// how many steps, 0, where the pieces are (0x18), where the steps are; a piece is 0xC8 bytes, with both sides' heads from 8 (the first one's speak for the whole
// file); a step is a piece, where it begins and where it ends. Turns of 0x4000.
bool visMusic(Container& disc, const Entry& entry, std::vector<Track>& tracks) {
  const Entry* beside = disc.find(entry.path.substr(0, entry.path.size() - 1) + (entry.path.back() == 'B' ? "H" : "h"));
  auto list = beside ? disc.open(*beside) : nullptr;
  auto file = disc.open(entry);
  uint8_t h[0xE0];
  Side l, t;
  if (!list || !file || !list->read(0, h, sizeof h) || std::memcmp(h, "HMG", 3) != 0 || be32(h + 16) != 0x18 || !sideAt(h + 0x20, l) || !sideAt(h + 0x80, t) || l.samples != t.samples) return false;
  RawSound r;
  r.codec = 'd', r.channels = 2, r.rate = int(l.rate), r.count = l.samples, r.offset = 0, r.size = file->size(), r.block = 0x4000, r.coefAt = 0x3C, r.coefStep = 0x60, r.beside = beside->path.substr(beside->path.size() - 3);
  // (Nearly always there is one piece, played again and again.)
  const int64_t steps = be32(h + 8), at = be32(h + 20);
  std::vector<uint8_t> s(size_t(std::min<int64_t>(steps, 1000)) * 12);
  if (be32(h + 4) == 1 && steps > 1 && list->read(at, s.data(), s.size())) {
    bool same = true;
    for (size_t i = 12; i < s.size(); i += 12) same = same && !std::memcmp(&s[i], &s[0], 12);
    const int64_t from = be32(&s[4]) / 16 * 14, to = be32(&s[8]) / 16 * 14;
    if (same && from < to && to <= r.count) r.loopStart = from, r.loopEnd = to;
  }
  tracks.push_back(rawTrack(entry.path, r, titled(entry.path)));
  return true;
}

// Artificial Mind & Movement's earlier kind (Scooby-Doo! Unmasked): "STREAM/MUMENU.INT" in turns of 0x3200; the levels' "x.sbh" say for each song its path, at 0x84
// whether it loops, at 0x88 the rate, from 0x8C and 0xCC both sides' filters, at 0xC4 how many bytes a side has.
bool listedStream(Container& disc, const Entry& entry, std::vector<Track>& tracks) {
  constexpr int64_t kTurn = 0x3200;
  const size_t folder = lowerCase(entry.path).rfind("stream/");
  if (folder == std::string::npos || entry.size < 100 << 10) return false;
  std::shared_ptr<std::vector<uint8_t>> lists;
  {
    std::lock_guard lock(disc.noteLock);
    auto& note = disc.notes["sbh lists"];
    if (!note) {
      // (Each level has the same songs once for every language.)
      auto all = std::make_shared<std::vector<uint8_t>>();
      std::set<std::string> had;
      for (const Entry& e : disc.files()) {
        if (!hasSuffix(lowerCase(e.path), ".sbh") || e.size > (8 << 20) || !had.insert(e.path.substr(e.path.rfind('/') + 1)).second) continue;
        auto f = disc.open(e);
        std::vector<uint8_t> w(f ? static_cast<size_t>(f->size()) : 0);
        if (w.size() < 0x120 || !f->read(0, w.data(), w.size())) continue;
        for (size_t k = 0; k + 0x110 < w.size(); ++k) if (w[k] == 'S' && !std::memcmp(&w[k], "STREAM\\", 7)) all->insert(all->end(), w.begin() + long(k), w.begin() + long(k) + 0x110);
      }
      note = all;
    }
    lists = std::static_pointer_cast<std::vector<uint8_t>>(note);
  }
  std::string looked = lowerCase(entry.path.substr(folder));
  std::replace(looked.begin(), looked.end(), '/', '\\');
  for (size_t at = 0; at + 0x110 <= lists->size(); at += 0x110) {
    const uint8_t* x = &(*lists)[at];
    if (lowerCase(std::string(reinterpret_cast<const char*>(x), strnlen(reinterpret_cast<const char*>(x), 0x80))) != looked) continue;
    const int64_t rate = be32(x + 0x88), bytes = be32(x + 0xC4);
    if (be32(x + 0x84) > 1 || rate < 8000 || rate > 48000 || bytes < 0x1000 || bytes * 2 > entry.size || bytes * 2 + kTurn * 4 < entry.size) continue;
    RawSound r;
    r.codec = 'd', r.channels = 2, r.rate = int(rate), r.count = bytes / 8 * 14, r.offset = 0, r.size = entry.size, r.block = int(kTurn), r.coefAt = 0, r.coefStep = 32;
    r.beside = "=" + inNumbers(x + 0x8C, 32) + inNumbers(x + 0xCC, 32);
    if (be32(x + 0x84) == 1) r.loopStart = 0, r.loopEnd = r.count;
    const std::string title = titled(entry.path);
    tracks.push_back(rawTrack(entry.path, r, title));
    tracks.back().about = (looked.compare(looked.rfind('\\') + 1, 2, "mu") == 0 ? "music/" : "sounds/") + title;
    return true;
  }
  return false;
}

// The same makers' layered songs of that time ("STREAM/LEV01/MUL01EXP.SST", Scaler): a level's "x.mtk" says for each its path, then two channels, the turn of 0x3200,
// how many layers and for each 0x104 bytes that begin with its name ("EXPLO1") and as many volumes as there are layers; then every channel in the order they lie in:
// 0x40 bytes, the filters, at 0x23 its first byte, at 0x38 how many bytes.
bool listedLayers(Container& disc, const Entry& entry, std::vector<Track>& tracks) {
  constexpr int64_t kTurn = 0x3200;
  using Lists = std::map<std::string, std::vector<uint8_t>>;
  const size_t folder = lowerCase(entry.path).rfind("stream/");
  if (folder == std::string::npos || entry.size < 100 << 10) return false;
  std::shared_ptr<Lists> lists;
  {
    std::lock_guard lock(disc.noteLock);
    auto& note = disc.notes["mtk lists"];
    if (!note) {
      auto all = std::make_shared<Lists>();
      std::set<std::string> had;
      for (const Entry& e : disc.files()) {
        if (!hasSuffix(lowerCase(e.path), ".mtk") || e.size > (1 << 20) || !had.insert(e.path.substr(e.path.rfind('/') + 1)).second) continue;
        auto f = disc.open(e);
        std::vector<uint8_t> w(f ? static_cast<size_t>(f->size()) : 0);
        if (w.size() < 0x400 || !f->read(0, w.data(), w.size())) continue;
        std::string path;
        for (size_t k = 0; k + 0x200 < w.size(); k += 4) {
          if (w[k] == 'S' && !std::memcmp(&w[k], "STREAM\\", 7)) {
            path = lowerCase(std::string(reinterpret_cast<const char*>(&w[k]), strnlen(reinterpret_cast<const char*>(&w[k]), 0x80)));
            continue;
          }
          const size_t many = be32(&w[k + 8]), heads = k + 12 + many * (0x104 + 4 * many);
          if (path.empty() || be32(&w[k]) != 2 || be32(&w[k + 4]) != kTurn || many < 1 || many > 8 || heads + many * 0x80 > w.size() || w[k + 12] < '0') continue;
          auto& kept = (*all)[path];
          if (kept.empty()) kept.assign(w.begin() + long(k), w.begin() + long(heads + many * 0x80));
          path.clear();
        }
      }
      note = all;
    }
    lists = std::static_pointer_cast<Lists>(note);
  }
  std::string looked = lowerCase(entry.path.substr(folder));
  std::replace(looked.begin(), looked.end(), '/', '\\');
  const auto found = lists->find(looked);
  auto file = found == lists->end() ? nullptr : disc.open(entry);
  if (!file) return false;
  const uint8_t* w = found->second.data();
  const size_t many = be32(w + 8);
  const int64_t each = file->size() / int64_t(many * 2);
  const size_t before = tracks.size();
  for (size_t i = 0; i < many; ++i) {
    const uint8_t* l = w + 12 + many * (0x104 + 4 * many) + i * 0x80;
    const int64_t bytes = be32(l + 0x38);
    uint8_t begins[2] = {};
    if (bytes < 32000 || bytes > each || bytes != int64_t(be32(l + 0x78)) || !file->read(int64_t(i * 2) * kTurn, begins, 1) || !file->read(int64_t(i * 2 + 1) * kTurn, begins + 1, 1) || begins[0] != l[0x23] || begins[1] != l[0x63]) continue;
    RawSound r;
    r.codec = 'l', r.channels = 2, r.rate = 32000, r.block = int(kTurn), r.offset = 0, r.size = file->size(), r.count = bytes / 8 * 14, r.period = each, r.skip = int64_t(many * 2) * 10000 + int64_t(i * 2) * 100 + int64_t(i * 2 + 1), r.coefAt = 0, r.coefStep = 32;
    r.loopStart = 0, r.loopEnd = r.count;
    r.beside = "=" + inNumbers(l, 32) + inNumbers(l + 0x40, 32);
    const std::string title = titled(entry.path) + (many > 1 ? " " + std::to_string(i + 1) : "");
    tracks.push_back(rawTrack(entry.path, r, title));
    tracks.back().about = "music/" + title;
  }
  return tracks.size() > before;
}

// "streams.res" (Lemony Snicket's A Series of Unfortunate Events, Samurai Jack, Digimon Rumble Arena 2): "res", at 8 where the songs' heads are, at 16 where the
// sound begins, at 24 how long the heads are. A head of 0x70 bytes: how it is stored (1 = 16-bit, high byte first, 2 = Nintendo's), channels, rate, bytes, where
// (from the beginning of the sound), both sides' filters from 16 and 62; turns of a single frame. Behind the heads how many names, 4, then for each its place, "musc"
// and how far its head is, both counted from there.
bool resStreams(Container& disc, const Entry& entry, std::vector<Track>& tracks) {
  auto file = disc.open(entry);
  uint8_t h[0x20];
  if (!file || entry.size < (4 << 20) || !file->read(0, h, sizeof h) || std::memcmp(h, "res\n", 4) != 0) return false;
  const int64_t heads = be32(h + 8), sound = be32(h + 16), long_ = be32(h + 24), both = be32(h + 12);
  if (heads < 0x20 || both < long_ + 8 || both > (4 << 20) || heads + both > file->size()) return false;
  std::vector<uint8_t> d(static_cast<size_t>(both) + 1, 0);
  if (!file->read(heads, d.data(), size_t(both))) return false;
  std::map<int64_t, std::string> names;
  const int64_t count = be32(&d[size_t(long_)]), list = long_ + 8;
  for (int64_t i = 0; i < count && list + i * 12 + 12 <= both; ++i) {
    const size_t at = size_t(list + i * 12);
    const int64_t name = int64_t(at) + be32(&d[at]), head = int64_t(at) + 8 + int32_t(be32(&d[at + 8]));
    if (name < both && head >= 0) names[head] = reinterpret_cast<const char*>(&d[size_t(name)]);
  }
  const size_t before = tracks.size();
  for (int64_t at = 0; at + 0x70 <= long_; at += 0x70) {
    const uint8_t* e = &d[size_t(at)];
    const int64_t how = e[0] << 8 | e[1], channels = e[2] << 8 | e[3], rate = be32(e + 4), bytes = be32(e + 8), from = sound + be32(e + 12);
    if (how < 1 || how > 2 || channels < 1 || channels > 2 || rate < 8000 || rate > 48000 || bytes < 4096 || from + bytes > file->size()) continue;
    RawSound r;
    r.codec = how == 1 ? 'b' : 'd', r.channels = int(channels), r.rate = int(rate), r.offset = from, r.size = bytes, r.block = how == 1 ? 2 : 8;
    if (how == 2) r.coefAt = heads + at + 16, r.coefStep = 46;
    const std::string name = names.count(at) ? names[at] : "Song " + std::to_string(at / 0x70 + 1);
    tracks.push_back(rawTrack(entry.path, r, titled(name)));
    tracks.back().about = name;
  }
  return tracks.size() > before;
}

// Outlaw Golf's ".SPH": at 32 how many channels (always one), at 40 the rate, at 0x34 how many half-bytes, its filters from 0x40; the sound from 0x80.
bool oneSide(Container& disc, const Entry& entry, std::vector<Track>& tracks) {
  auto file = disc.open(entry);
  uint8_t h[0x88];
  if (!file || entry.size < 20000 || !file->read(0, h, sizeof h) || be32(h + 0x20) != 1 || h[0x80] != h[0x63]) return false;
  const int64_t rate = be32(h + 0x28), nibbles = be32(h + 0x34);
  if (rate < 8000 || rate > 48000 || nibbles / 2 > file->size() - 0x80 || nibbles < rate) return false;
  RawSound r;
  r.codec = 'd', r.channels = 1, r.rate = int(rate), r.offset = 0x80, r.size = file->size() - 0x80, r.coefAt = 0x40, r.coefStep = 32, r.count = nibbles / 16 * 14;
  tracks.push_back(rawTrack(entry.path, r, titled(entry.path)));
  return true;
}

// Konami's "MUSIC.MCP" (Frogger Beyond, TMNT: Mutant Melee): where each song is and how big, two numbers each, up to 0x800; a song is its rate, both sides' filters
// (from 4 and 50), the sound from 0x80 in turns of 0x8000.
bool konamiMusic(Container& disc, const Entry& entry, std::vector<Track>& tracks) {
  auto file = disc.open(entry);
  uint8_t list[0x800];
  if (!file || !file->read(0, list, sizeof list) || be32(list) != 0x800) return false;
  const size_t before = tracks.size();
  for (size_t i = 0; i + 8 <= sizeof list; i += 8) {
    const int64_t from = be32(list + i), size = be32(list + i + 4);
    uint8_t h[0x88];
    if (size < 0x10080 || from < 0x800 || from + size > file->size() || !file->read(from, h, sizeof h)) continue;
    const int64_t rate = be32(h);
    if (rate < 8000 || rate > 48000 || h[0x27] != h[0x80]) continue;
    RawSound r;
    r.codec = 'd', r.channels = 2, r.rate = int(rate), r.offset = from + 0x80, r.size = (size - 0x80) / 0x10000 * 0x10000, r.block = 0x8000, r.coefAt = from + 4, r.coefStep = 46;
    // (The last turns are filled up with nothing.)
    std::vector<uint8_t> last(0x8000);
    size_t used = 0;
    if (file->read(from + 0x80 + r.size - 0x10000, last.data(), last.size())) for (size_t k = 0; k < last.size(); ++k) if (last[k]) used = k + 1;
    r.count = ((r.size / 2 - 0x8000) + int64_t((used + 7) / 8) * 8) / 8 * 14;
    tracks.push_back(rawTrack(entry.path, r, "Song " + std::to_string(i / 8 + 1)));
  }
  return tracks.size() > before;
}

// Stormfront's streams (The Two Towers): "strmHdrs.hdl" holds the heads of all "*.mib" beside it: "FSTR", at 8 how many, from 16 on 20 bytes each (the name as a
// check number, where its head is). A head: channels at 2, bytes of a channel, at 8 a turn's bytes and the rate, two Nintendo heads from 0x10 (filters, at 0x23 the
// first frame's byte), 0x30 bytes each. A stream's head is the one of its size whose first bytes fit; where several fit that differ, it is left out.
bool streamHeads(Container& disc, const Entry& entry, std::vector<Track>& tracks) {
  auto list = entry.size < (4 << 20) ? disc.open(entry) : nullptr;
  std::vector<uint8_t> d(list ? size_t(list->size()) : 0);
  if (d.size() < 64 || !list->read(0, d.data(), d.size()) || std::memcmp(d.data(), "FSTR", 4) != 0) return false;
  std::multimap<int64_t, size_t> bySize;
  for (size_t i = 0; i < be32(&d[8]) && 36 + i * 20 <= d.size(); ++i) {
    const size_t at = be32(&d[20 + i * 20]);
    if (at + 0x70 > d.size()) return false;
    bySize.emplace(int64_t(be32(&d[at + 4])) * be16(&d[at + 2]), at);
  }
  const std::string folder = entry.path.substr(0, entry.path.rfind('/') + 1);
  std::vector<Entry> files;
  for (const Entry& e : disc.files()) if (e.path.compare(0, folder.size(), folder) == 0 && extensionOf(e.path) == "mib" && e.size > 200000) files.push_back(e);
  for (const Entry& e : files) {
    auto sound = disc.open(e);
    const uint8_t* head = nullptr;
    bool sure = true;
    for (auto [p, last] = bySize.equal_range(e.size); sound && p != last; ++p) {
      const uint8_t* h = &d[p->second];
      const int64_t turn = be16(h + 8);
      const int channels = be16(h + 2);
      uint8_t left = 0, right = 0;
      if (channels < 1 || channels > 2 || turn < 0x100 || !sound->read(0, &left, 1) || left != h[0x33]) continue;
      if (channels == 2 && (!sound->read(std::min<int64_t>(turn, e.size / 2), &right, 1) || right != h[0x63])) continue;
      if (head && std::memcmp(head + 8, h + 8, channels * 0x30) != 0) sure = false;
      head = h;
    }
    if (!head || !sure) continue;
    RawSound r;
    r.codec = 'h', r.channels = be16(head + 2), r.rate = be16(head + 10), r.offset = 0, r.size = e.size, r.block = r.channels > 1 ? int(be16(head + 8)) : 0;
    r.count = int64_t(be32(head + 4)) / 8 * 14, r.coefAt = 0, r.coefStep = 32, r.beside = "=" + inNumbers(head + 0x10, 32) + (r.channels > 1 ? inNumbers(head + 0x40, 32) : "");
    if (r.rate < 8000 || r.rate > 48000) continue;
    tracks.push_back(rawTrack(e.path, r, titled(e.path)));
    // (A mission's score is called after its number, "14F2ALT1"; with "_amb" it is the wind there, with "IGC" a scene with its speakers.)
    const std::string name = lowerCase(e.path.substr(folder.size()));
    const bool mission = name.size() > 9 && std::isdigit(static_cast<unsigned char>(name[0])) && std::isdigit(static_cast<unsigned char>(name[1])), menu = name.rfind("int", 0) == 0;
    if ((mission || menu) && r.count > r.rate * 20) tracks.back().about = name.find("_amb") != std::string::npos || name.find("igc") != std::string::npos || name.find("sfx") != std::string::npos ? "sounds/ambience" : "music/score";
  }
  return true;
}

// Spyro: Enter the Dragonfly: a level's table of sounds ("x.spt": A20C0007, how many, 0x9C bytes each) begins with its song, kind 7, a file of its own without a head:
// at 12 its size, at 28 the rate, at 48 the filters, at 94 its name ("DD.AIF" is DD.ilg). One side only.
bool dragonflySong(Container& disc, const Entry& entry, std::vector<Track>& tracks) {
  auto list = entry.size > 0x80 && entry.size < (1 << 20) ? disc.open(entry) : nullptr;
  uint8_t h[8 + 0x9C];
  if (!list || !list->read(0, h, sizeof h) || be32(h) != 0xA20C0007u) return false;
  const uint8_t* e = h + 8;
  if (be32(e + 4) != 7) return true;
  std::string name;
  for (const uint8_t* p = e + 94; p < h + sizeof h && *p && *p != '.'; ++p) name += char(*p);
  const Entry* song = disc.find(entry.path.substr(0, entry.path.rfind('/') + 1) + name + ".ilg");
  RawSound r;
  r.codec = 'd', r.channels = 1, r.rate = int(be32(e + 28)), r.offset = 0, r.size = be32(e + 12), r.count = r.size / 8 * 14, r.coefAt = 0, r.coefStep = 32, r.beside = "=" + inNumbers(e + 48, 32);
  if (!song || song->size != r.size || r.rate < 8000 || r.rate > 48000) return true;
  Track t = rawTrack(song->path, r, titled(song->path));
  if (std::any_of(tracks.begin(), tracks.end(), [&](const Track& x) { return x.file == t.file; })) return true;
  t.about = "music/song";
  tracks.push_back(std::move(t));
  return true;
}

// Shiny's archives (Enter the Matrix): six numbers, the first how many files; 16 bytes each: the name's number (they are in its order), how big packed, where,
// how big; counted from behind all its lists, which is what the file has too much. Streams lie in "wad1.dfu" without heads, 0x8000 bytes of each side in turn;
// their heads are in "wad_adh.dfu", 0x40 bytes a side: the filters, at 0x23 the first byte of sound, at 0x34 how many half bytes.
struct ShinyFile { uint32_t name, packed, from, size; };
int64_t shinyList(Source& file, std::vector<ShinyFile>& files) {
  uint8_t h[24];
  if (!file.read(0, h, sizeof h)) return -1;
  const uint32_t count = be32(h);
  if (count < 1 || count > 100000 || 24 + int64_t(count) * 16 > file.size()) return -1;
  std::vector<uint8_t> list(size_t(count) * 16);
  if (!file.read(24, list.data(), list.size())) return -1;
  int64_t end = 0;
  for (size_t i = 0; i < count; ++i) {
    const uint8_t* e = &list[i * 16];
    files.push_back({be32(e), be32(e + 4), be32(e + 8), be32(e + 12)});
    end = std::max(end, int64_t(files.back().from) + files.back().packed);
  }
  const int64_t base = file.size() - end;
  return base >= 24 + int64_t(count) * 16 && base < (1 << 22) ? base : -1;
}

bool shinySongs(Container& disc, const Entry& entry, std::vector<Track>& tracks) {
  const std::string folder = entry.path.substr(0, entry.path.rfind('/') + 1);
  auto heads = disc.open(entry);
  std::vector<ShinyFile> all;
  const int64_t base = heads ? shinyList(*heads, all) : -1;
  if (base < 0) return false;
  struct Head { uint32_t name, half; uint8_t bytes[0x80]; };
  std::vector<Head> known;
  for (const ShinyFile& f : all) {
    Head k;
    if (f.size != 0x80 || !heads->read(base + f.from, k.bytes, sizeof k.bytes) || be32(k.bytes + 0x34) != be32(k.bytes + 0x74)) continue;
    k.name = f.name, k.half = be32(k.bytes + 0x34);
    known.push_back(k);
  }
  int number = 0;
  for (const Entry& e : std::vector<Entry>(disc.files())) {
    if (e.path == entry.path || e.size < (1 << 20) || extensionOf(e.path) != "dfu" || e.path.rfind(folder, 0) != 0) continue;
    auto file = disc.open(e);
    std::vector<ShinyFile> files;
    const int64_t from = file ? shinyList(*file, files) : -1;
    if (from < 0) continue;
    for (const ShinyFile& f : files) {
      uint8_t left[8], right[8];
      if (f.packed != f.size || f.size % 0x10000 || f.size < 0x80000 || !file->read(from + f.from, left, 8) || !file->read(from + f.from + 0x8000, right, 8)) continue;
      const Head* best = nullptr;
      // (The stream's number is a little higher than that of its head.)
      for (const Head& k : known) if (k.bytes[0x23] == left[0] && k.bytes[0x63] == right[0] && k.half <= f.size && k.half + 0x10000 > f.size && k.name < f.name && (!best || k.name > best->name)) best = &k;
      if (!best) continue;
      RawSound r;
      r.codec = 'd', r.channels = 2, r.rate = 32000, r.offset = from + f.from, r.size = f.size, r.block = 0x8000, r.count = int64_t(best->half) / 16 * 14, r.coefAt = 0, r.coefStep = 32;
      r.beside = "=" + inNumbers(best->bytes, 32) + inNumbers(best->bytes + 0x40, 32);
      tracks.push_back(rawTrack(e.path, r, "Song " + std::to_string(++number)));
    }
  }
  return number > 0;
}

// LucasArts' archives (Gladius: " ceb", 3, 8; how many; then 16 bytes each, low byte first: the name as a number, where, 0, how big). A sound has an ordinary GameCube
// head; one in stereo a second head at 0x60, and behind each head (0x58) how big its side is and where it begins: the whole left side, then the whole right one.
bool becSongs(Container& disc, const Entry& entry, std::vector<Track>& tracks) {
  auto file = disc.open(entry);
  uint8_t h[16];
  if (!file || !file->read(0, h, sizeof h) || std::memcmp(h, " ceb", 4) != 0 || le32(h + 4) != 0x08000003u) return false;
  const uint32_t count = le32(h + 8);
  if (count < 1 || count > 60000) return false;
  std::vector<uint8_t> list(size_t(count) * 16);
  if (!file->read(16, list.data(), list.size())) return false;
  std::vector<std::pair<int64_t, int64_t>> places;
  for (uint32_t i = 0; i < count; ++i) if (const uint8_t* e = &list[size_t(i) * 16]; le32(e + 12) >= 0x10000) places.push_back({le32(e + 4), le32(e + 12)});
  std::sort(places.begin(), places.end());
  int songs = 0, sounds = 0;
  for (const auto& [from, bytes] : places) {
    uint8_t p[0xC0];
    if (from + bytes > file->size() || !file->read(from, p, sizeof p)) continue;
    const int64_t side = be32(p + 0x58), left = be32(p + 0x5C), right = be32(p + 0x60 + 0x5C), rate = be32(p + 8), samples = be32(p);
    if (std::memcmp(p, p + 0x60, 12) != 0 || left != 0xC0 || be32(p + 0x60 + 0x58) != side || right < left + side || right > left + side + 32 || right + side > bytes) continue;
    if (rate < 8000 || rate > 48000 || (side + 7) / 8 * 14 < samples) continue;
    RawSound r;
    r.codec = 'd', r.channels = 2, r.rate = int(rate), r.offset = from + left, r.block = int(right - left), r.size = (right - left) * 2, r.count = samples, r.coefAt = from + 0x1C, r.coefStep = 0x60;
    const bool song = rate == 32000;  // (the rooms' and the crowd's noise: 24,000)
    Track t = rawTrack(entry.path, r, song ? "Song " + std::to_string(++songs) : "Sound " + std::to_string(++sounds));
    t.about = song ? "music/song" : "sounds/ambience";
    tracks.push_back(std::move(t));
  }
  return true;
}

// EA Redwood's level files (The Lord of the Rings: The Return of the King): "STOC", the sections (16 bytes each: kind, name, place, size), then what no section holds: the
// streams. A section is a chain of parts with a name and a size; those called SONO carry the sound's own list in pieces: a stream is its rate, 0, its place among the
// streams, its size, what its last turn lacks, how many turns of 0x8000 a side, the turn it goes back to (-1: none) and its channels. Every turn has 0x100 bytes in front
// that are no sound: in the first (later in all) the filters, then the turn's number.
// The Third Age has a second version: 32 bytes a section, the streams in the ".sas" beside it, rates times 1.024.
// On the PlayStation 2 (".sco", ".scp") all of it low byte first, the rates as its sound chip's pitch (4096: 48,000 Hz), turns without anything in front, the last one whole.
bool stocSongs(Container& disc, const Entry& entry, std::vector<Track>& tracks) {
  auto file = disc.open(entry);
  uint8_t h[0x38];
  if (!file || !file->read(0, h, sizeof h)) return false;
  const bool low = std::memcmp(h, "COTS", 4) == 0;  // the PlayStation 2's
  if (std::memcmp(h, low ? "COTS" : "STOC", 4) != 0 || std::memcmp(h + 16, h, 4) != 0) return false;
  auto word = [low](const uint8_t* p) -> uint32_t { return low ? le32(p) : be32(p); };
  auto half = [low](const uint8_t* p) -> int64_t { return low ? p[0] | p[1] << 8 : be16(p); };
  const bool later = word(h + 0x14) == 2;
  const uint32_t count = word(h + (later ? 0x1C : 0x18));
  const size_t each = later ? 32 : 16, place_ = later ? 4 : 8;
  if (count < 1 || count > 2000) return false;
  std::vector<uint8_t> list(size_t(count) * each), d;
  if (!file->read(later ? 0x38 : 0x28, list.data(), list.size())) return false;
  const Entry* store = &entry;
  if (low && extensionOf(entry.path) == "sco") {
    // (The same level for two players, every song at half the rate: the other has them whole.)
    const std::string want = lowerCase(entry.path.substr(0, entry.path.size() - 1)) + "p";
    for (const Entry& e : disc.files()) if (e.path.size() == want.size() && lowerCase(e.path) == want) return true;
  }
  if (later) {
    store = nullptr;
    const std::string want = lowerCase(entry.path.substr(0, entry.path.size() - 4)) + ".sas";
    for (const Entry& e : disc.files()) if (e.path.size() == want.size() && lowerCase(e.path) == want) store = &e;
    if (!store) return false;
  }
  int64_t base = 0;
  for (uint32_t i = 0; i < count && !later; ++i) base = std::max<int64_t>(base, int64_t(word(&list[i * each + place_])) + word(&list[i * each + place_ + 4]));
  for (uint32_t i = 0; i < count; ++i) {
    int64_t at = word(&list[i * each + place_]);
    const int64_t end = std::min<int64_t>(at + word(&list[i * each + place_ + 4]), file->size());
    uint8_t p[20];
    while (at + int64_t(sizeof p) <= end && file->read(at, p, sizeof p)) {
      const int64_t size = word(p + 4);
      if (size < 8 || at + size > end) break;
      if (std::memcmp(p, low ? "ONOS" : "SONO", 4) == 0 && std::memcmp(p + 16, low ? "TADS" : "SDAT", 4) == 0 && size > 0x40 && d.size() < (64u << 20)) {
        const size_t had = d.size();
        d.resize(had + size_t(size - 0x40));
        if (!file->read(at + 0x40, &d[had], size_t(size - 0x40))) return false;
      }
      at += size;
    }
  }
  std::map<int64_t, RawSound> found;
  for (size_t o = 0; o + 24 <= d.size(); o += 4) {
    const uint8_t* p = &d[o];
    const int64_t rate = low ? int64_t(word(p)) * 48000 / 4096 : later ? (int64_t(be32(p)) * 1000 + 512) / 1024 : be32(p), place = base + word(p + 8), size = word(p + 12);
    const int64_t lacks = half(p + 16), turns = half(p + 18), back = half(p + 20), channels = p[22];
    if (rate < 8000 || rate > 48000 || word(p + 4) != 0 || channels < 1 || channels > 2 || p[23] != 0 || size < 0x200 || size % (32 * channels) || place + size > store->size) continue;
    if (back != 0xFFFF && back >= turns) continue;
    RawSound r;
    if (low) {
      const int64_t turn = turns > 0 ? size / channels / turns : 0;
      if ((turn != 0x4000 && turn != 0x8000 && turn != 0x2000 && turn != 0x10000) || turn * turns * channels != size || lacks >= turn || lacks % 16 || place % 2048) continue;
      r.channels = int(channels), r.rate = int(rate), r.offset = place, r.size = size, r.block = channels > 1 ? int(turn) : 0, r.count = (size / channels - lacks) / 16 * 28;
      if (back != 0xFFFF && r.count > rate * 4) r.loopStart = back * turn / 16 * 28, r.loopEnd = r.count;
      if (r.loopStart < r.count) found[place] = r;
      continue;
    }
    if (size / channels != turns * 0x8000 - lacks) continue;
    r.codec = 'h', r.channels = int(channels), r.rate = int(rate), r.offset = r.coefAt = place, r.size = size, r.block = channels > 1 ? 0x7F00 : 0, r.coefStep = channels > 1 ? 0x8000 : 0;
    r.period = 0x8000, r.skip = 0x100, r.count = (size / channels - turns * 0x100) / 8 * 14;
    if (r.count < 28) continue;
    if (back != 0xFFFF && r.count > rate * 4) r.loopStart = back * 0x7F00 / 8 * 14, r.loopEnd = r.count;
    found[place] = r;
  }
  int number = 0;
  for (const auto& [place, r] : found) {
    Track t = rawTrack(store->path, r, titled(entry.path) + " " + std::to_string(++number));
    // (Songs are kept at 22,050 Hz and go round, later at 48,000 and 44,100; the battle's and the wind's noise at 20,000 and 40,000.)
    // (On the PlayStation 2 the rates say nothing. In The Third Age a song goes back to behind its beginning, wind and crowds to the very start; the rest is heard.)
    if (low && later && r.channels == 2 && r.loopStart == 0) t.about = "sounds/ambience";
    else if (low ? r.channels == 2 && r.loopStart > 0 : r.channels == 2 && r.loopStart >= 0) t.about = !low && (std::abs(r.rate - 20000) < 100 || std::abs(r.rate - 40000) < 200) ? "sounds/ambience" : "music/song";
    tracks.push_back(std::move(t));
  }
  return !found.empty();
}

// A bank of Factor 5's sound system in one file, made for one song of two long samples, its sides (Batman: Dark Tomorrow): -1, 0, 0x100, 0x10; at 0x28 where the
// samples' list is and its size, at 0x38 the same for the sound.
bool musyxPair(Container& disc, const Entry& entry, std::vector<Track>& tracks) {
  auto file = entry.size > 200000 ? disc.open(entry) : nullptr;
  uint8_t h[0x40];
  if (!file || !file->read(0, h, sizeof h) || be32(h) != 0xFFFFFFFFu || be32(h + 8) != 0x100 || be32(h + 12) != 0x10) return false;
  const int64_t list = be32(h + 0x28), sound = be32(h + 0x38);
  std::vector<uint8_t> d(be32(h + 0x2C));
  if (d.size() != 0x94 || sound + int64_t(be32(h + 0x3C)) > entry.size || !file->read(list, d.data(), d.size()) || be32(&d[0x40]) != 0xFFFFFFFFu) return false;
  const int64_t rate = be32(&d[12]) & 0xFFFFFF, samples = be32(&d[16]), left = be32(&d[4]), right = be32(&d[36]), filters = be32(&d[28]), others = be32(&d[60]);
  if (rate < 8000 || rate > 48000 || samples < rate * 10 || be32(&d[48]) != samples || right - left < samples / 14 * 8 || others + 0x28 > int64_t(d.size())) return false;
  RawSound r;
  r.codec = 'd', r.channels = 2, r.rate = int(rate), r.count = samples, r.offset = sound + left, r.block = int(right - left), r.coefAt = list + filters + 8, r.coefStep = int(others - filters);
  r.size = std::min<int64_t>(int64_t(r.block) + (samples + 13) / 14 * 8, entry.size - r.offset);
  if (const int64_t loop = be32(&d[24]); loop > rate) r.loopStart = be32(&d[20]), r.loopEnd = std::min(samples, r.loopStart + loop);
  tracks.push_back(rawTrack(entry.path, r, titled(entry.path)));
  return true;
}

// Midway's lists (Mortal Kombat: Deadly Alliance), "music_*.gsb": at 0x3C where its streams are, at 0x40 how many; each 52 bytes: a number, its kind, the rate, 0,
// its name, and where in CombinedADP.cmb beside it both sides are, each with Nintendo's own head of 0x60 bytes.
bool midwayLists(Container& disc, const Entry& entry, std::vector<Track>& tracks) {
  const size_t name = entry.path.rfind('/') + 1;
  if (lowerCase(entry.path.substr(name)).compare(0, 6, "music_") != 0 || entry.size > 0x10000 || entry.size < 0x60) return false;
  const Entry* store = nullptr;
  for (const Entry& e : disc.files()) if (e.path.size() > name && e.path.compare(0, name, entry.path, 0, name) == 0 && lowerCase(e.path.substr(name)) == "combinedadp.cmb") store = &e;
  auto list = disc.open(entry);
  auto file = store ? disc.open(*store) : nullptr;
  std::vector<uint8_t> d(size_t(entry.size));
  if (!file || !list || !list->read(0, d.data(), d.size())) return false;
  const size_t before = tracks.size(), from = be32(&d[0x3C]), count = be32(&d[0x40]);
  for (size_t i = 0; i < count && from + (i + 1) * 0x34 <= d.size(); ++i) {
    const uint8_t* p = &d[from + i * 0x34];
    const int64_t left = be32(p + 0x2C), right = be32(p + 0x30), rate = be32(p + 4);
    uint8_t a[0x60], b[0x60];
    if (left == right || !file->read(left, a, sizeof a) || !file->read(right, b, sizeof b) || be32(a) != be32(b) || int64_t(be32(a + 8)) != rate || rate < 8000 || rate > 48000) continue;
    RawSound r;
    r.codec = 'd', r.channels = 2, r.rate = int(rate), r.offset = left + 0x60, r.block = int(right - left), r.count = be32(a), r.coefAt = left + 28, r.coefStep = r.block;
    r.size = r.block + (int64_t(be32(a + 4)) + 1) / 2;
    if (right < left || r.offset + r.size > file->size()) continue;
    tracks.push_back(rawTrack(store->path, r, std::string(reinterpret_cast<const char*>(p + 12), strnlen(reinterpret_cast<const char*>(p + 12), 32))));
  }
  return tracks.size() > before;
}

// Midway's later banks (Mortal Kombat: Deception), "*.msg" with a list beside it: 2, how many streams and one more, where the sounds kept in memory are (at 16); from
// 0x4C 48 bytes for each: a number, place, bytes, where its head is, 0x4E, "in memory", "two sides", then the same five for the right side. In a head the rate is at
// 8 and the filters are at 32.
bool midwayBank(Container& disc, const Entry& entry, std::vector<Track>& tracks) {
  const size_t name = entry.path.rfind('/') + 1;
  const std::string low = lowerCase(entry.path.substr(name));
  // (The endings are told by a speaker.)
  if ((low.find("music") == std::string::npos && low.find("jukebox") == std::string::npos) || low.find("ending") != std::string::npos) return false;
  auto file = disc.open(entry);
  uint8_t h[0x4C];
  if (!file || !file->read(0, h, sizeof h) || be32(h) != 2) return false;
  const uint32_t count = be32(h + 4) - 1, memory = be32(h + 16);
  const size_t before = tracks.size();
  for (uint32_t i = 0; i < count && count < 2000; ++i) {
    uint8_t p[48], a[0x4E];
    if (!file->read(0x4C + int64_t(i) * 48, p, sizeof p) || be32(p + 16) != 0x4E || be32(p + 24) != 1 || be32(p) != be32(p + 28) || !file->read(be32(p + 12), a, sizeof a)) continue;
    const int64_t left = be32(p + 4), apart = int64_t(be32(p + 32)) - left, bytes = be32(p + 8), rate = be32(a + 8);
    if (rate < 8000 || rate > 48000 || bytes < 0x1000 || (apart != 0x2000 && apart < bytes) || bytes != be32(p + 36)) continue;
    RawSound r;
    r.codec = 'd', r.channels = 2, r.rate = int(rate), r.block = int(apart), r.offset = left + (be32(p + 20) ? memory : 0), r.coefAt = be32(p + 12) + 32, r.coefStep = int(be32(p + 40) - be32(p + 12));
    r.count = bytes / 8 * 14 + std::max<int64_t>(0, bytes % 8 * 2 - 2);
    r.size = std::min<int64_t>((bytes + apart - 1) / apart * apart * 2, file->size() - r.offset);
    tracks.push_back(rawTrack(entry.path, r, entry.path.substr(name, entry.path.size() - name - 4) + " " + std::to_string(i + 1)));
  }
  return tracks.size() > before;
}

// Mass Media's archives "BOLT" (Muppets Party Cruise, Shrek Super Party, Namco Museum): from 16 the groups: how many things (the lower half), how big, where its
// list is, 0; a list has for each thing its kind, size, place and the name's number.
std::vector<BoltItem> boltItems(Source& file) {
  std::vector<BoltItem> all;
  uint8_t h[32];
  if (!file.read(0, h, sizeof h) || std::memcmp(h, "BOLT", 4) != 0 || be32(h + 12) > file.size()) return all;
  const int64_t first = be32(h + 24);
  if (first < 32 || first > 0x10000) return all;
  for (int64_t at = 16; at + 16 <= first; at += 16) {
    uint8_t g[16];
    if (!file.read(at, g, sizeof g)) return all;
    const size_t count = be32(g) & 0xFFFF;
    std::vector<uint8_t> list(count * 16);
    if (!count || count > 5000 || !file.read(be32(g + 8), list.data(), list.size())) continue;
    for (size_t i = 0; i < count; ++i) {
      const int64_t size = be32(&list[i * 16 + 4]), from = be32(&list[i * 16 + 8]);
      if (size > 0x10000 && from + size <= file.size()) all.push_back({from, size});
    }
  }
  return all;
}

// Its songs with Nintendo's numbers: 0x80000000 and how many channels; the rate at 8, half-bytes at 0x14, both sides' filters from 0x3C and 0x6A; the sound from
// 0x800 in turns of 0x1000. (Songs in the disc drive's own kind are found by addBolt.)
bool boltSongs(Container& disc, const Entry& entry, std::vector<Track>& tracks) {
  auto file = disc.open(entry);
  if (!file) return false;
  const size_t before = tracks.size();
  int number = 0;
  for (const BoltItem& i : boltItems(*file)) {
    uint8_t h[0x90], s = 0;
    ++number;
    if (!file->read(i.at, h, sizeof h) || be32(h) != 0x80000002u || !file->read(i.at + 0x800, &s, 1) || s != h[0x5F]) continue;
    const int64_t rate = be32(h + 8), nibbles = be32(h + 0x14);
    if (rate < 8000 || rate > 48000 || nibbles > i.size) continue;
    RawSound r;
    r.codec = 'd', r.channels = 2, r.rate = int(rate), r.offset = i.at + 0x800, r.size = i.size - 0x800, r.block = 0x1000, r.coefAt = i.at + 0x3C, r.coefStep = 46, r.count = nibbles / 16 * 14;
    tracks.push_back(rawTrack(entry.path, r, "Song " + std::to_string(number)));
  }
  return tracks.size() > before;
}

// A song as one long sample of Factor 5's sound system (Wreckless): "x.samp" is the sound, "x.sdir" says: 0x20 bytes for each sample (at 4 where, at 12 the key and the
// rate, at 16 how long, at 20 where the loop begins, at 24 how long it is, at 28 where its filters are, 8 bytes before the 16 numbers), then -1.
bool musyxSample(Container& disc, const Entry& entry, std::vector<Track>& tracks) {
  const Entry* beside = entry.size > 200000 ? disc.find(entry.path.substr(0, entry.path.size() - 4) + "sdir") : nullptr;
  auto list = beside && beside->size < 0x200 ? disc.open(*beside) : nullptr;
  if (!list) return false;
  std::vector<uint8_t> d(static_cast<size_t>(list->size()));
  if (d.size() < 0x4C || !list->read(0, d.data(), d.size()) || be32(&d[0x20]) != 0xFFFFFFFFu) return false;
  const int64_t rate = be32(&d[12]) & 0xFFFFFF, samples = be32(&d[16]), from = be32(&d[4]), filters = be32(&d[28]);
  if (rate < 8000 || rate > 48000 || samples < rate * 10 || from + samples / 14 * 8 > entry.size || filters + 0x28 > int64_t(d.size())) return false;
  RawSound r;
  r.codec = 'd', r.channels = 1, r.rate = int(rate), r.offset = from, r.size = entry.size - from, r.count = samples, r.coefAt = filters + 8, r.coefStep = 32, r.beside = "sdir";
  if (const int64_t loop = be32(&d[24]); loop > rate) r.loopStart = be32(&d[20]), r.loopEnd = std::min(samples, r.loopStart + loop);
  tracks.push_back(rawTrack(entry.path, r, titled(entry.path)));
  return true;
}

// Spawn - Armageddon: how many songs, then 0x78 bytes for each: where it is, bytes, channels, turns, samples, nibbles, rate, loop, from, to, 0, one set of filters
// for both sides, and at 0x70 what it is called.
bool spawnPak(Container& disc, const Entry& entry, std::vector<Track>& tracks) {
  auto file = disc.open(entry);
  uint8_t top[8];
  if (!file || !file->read(0, top, sizeof top)) return false;
  const int64_t many = be32(top);
  if (many < 1 || many > 4000 || be32(top + 4) != uint32_t((4 + many * 0x78 + 31) & ~int64_t(31))) return false;
  const size_t before = tracks.size();
  for (int64_t i = 0; i < many; ++i) {
    uint8_t h[0x78];
    const int64_t at = 4 + i * 0x78;
    if (!file->read(at, h, sizeof h)) break;
    const int64_t offset = be32(h), samples = be32(h + 16), rate = be32(h + 24), block = be32(h + 12);
    const int channels = h[11];
    if (channels < 1 || channels > 2 || block < 8 || block > 0x40000 || rate < 8000 || rate > 48000 || samples < rate || offset >= file->size()) continue;
    if (std::all_of(h + 0x2C, h + 0x4C, [](uint8_t c) { return c == 0; })) continue; // (silence, "ADUMMY")
    RawSound r;
    const int64_t each = (samples + 13) / 14 * 8;
    r.codec = channels == 2 ? 'h' : 'd', r.channels = channels, r.rate = int(rate), r.count = samples, r.offset = offset, r.coefAt = at + 0x2C, r.coefStep = 0, r.block = int(block);
    r.size = std::min(each * channels, file->size() - offset);
    if (h[0x1D] == 1) r.loopStart = samplesIn(be32(h + 0x20)), r.loopEnd = std::min(samples, samplesIn(be32(h + 0x24)) + 1);
    std::string name;
    for (int k = 0; k < 8 && h[0x70 + k] > 32 && h[0x70 + k] < 127; ++k) name += char(h[0x70 + k]);
    tracks.push_back(rawTrack(entry.path, r, name.empty() ? titled(entry.path) + " " + std::to_string(i + 1) : name));
  }
  return tracks.size() > before;
}

// Superman - Shadow of Apokolips: a list of files behind "Hello World!" (at 0x80, 32 bytes each: 0x12340020, size, sum, place in units of 0x800, name; the files
// begin after the list). Songs are "4003.str": Nintendo's heads of both sides at 0 and 0x80, the sound from 0x800. "music.cfg" says what the numbers are for:
// "_Boss01,0,1,0,2,0,1" two pieces, 0 and 1, and in the second table, one line for each piece, the third number from the end is the file.
bool numberedSongs(Container& disc, const Entry& entry, std::vector<Track>& tracks) {
  auto file = disc.open(entry);
  uint8_t top[0x80];
  if (!file || !file->read(0, top, sizeof top) || std::memcmp(top, "Hello World!", 12) != 0) return false;
  const int64_t size = le32(top + 0x60), unit = le32(top + 0x68);
  if (size < 32 || size > (1 << 20) || unit != 0x800) return false;
  std::vector<uint8_t> list(static_cast<size_t>(size));
  if (!file->read(0x80, list.data(), list.size())) return false;
  const int64_t base = (0x80 + size + unit - 1) / unit * unit;
  struct Song { std::string name; int64_t at, size; };
  std::vector<Song> songs;
  std::string table;
  for (size_t o = 0; o + 32 <= list.size() && le32(&list[o]) == 0x12340020; o += 32) {
    Song s{std::string(reinterpret_cast<const char*>(&list[o + 16]), strnlen(reinterpret_cast<const char*>(&list[o + 16]), 16)), base + int64_t(le32(&list[o + 12])) * unit, int64_t(le32(&list[o + 4]))};
    if (s.name == "music.cfg" && s.size < (1 << 20)) {
      table.resize(size_t(s.size));
      if (!file->read(s.at, table.data(), table.size())) table.clear();
    }
    songs.push_back(std::move(s));
  }
  // What each number is called.
  std::map<int, std::string> called;
  std::vector<std::string> lines;
  for (size_t at = 0; at < table.size();) {
    const size_t end = std::min(table.find_first_of("\r\n", at), table.size());
    if (end > at) lines.push_back(table.substr(at, end - at));
    at = end + 1;
  }
  const auto numbers = [](const std::string& line, size_t from) {
    std::vector<int> all;
    for (size_t at = from; at != std::string::npos && at < line.size();) all.push_back(std::atoi(line.c_str() + at)), at = line.find(',', at), at = at == std::string::npos ? at : at + 1;
    return all;
  };
  const auto voices = std::find_if(lines.begin(), lines.end(), [](const std::string& l) { return l.rfind("Voc[", 0) == 0; });
  for (auto line = lines.begin(); line != voices && voices != lines.end(); ++line) {
    const size_t comma = line->find(',');
    if (comma == std::string::npos || (*line)[0] == '{') continue;
    const std::vector<int> n = numbers(*line, comma + 1);
    for (size_t i = 4; i < n.size(); ++i) {
      if (n[i] < 0 || voices - lines.begin() + 1 + n[i] >= int(lines.size())) continue;
      const std::vector<int> v = numbers(*(voices + 1 + n[i]), 0);
      if (v.size() < 4) continue;
      std::string name = line->substr((*line)[0] == '_' ? 1 : 0, comma - ((*line)[0] == '_' ? 1 : 0));
      std::replace(name.begin(), name.end(), '_', ' ');
      called.emplace(v[v.size() - 3], n[3] > 1 ? name + " - " + std::to_string(i - 3) : name);
    }
  }
  const size_t before = tracks.size();
  for (const Song& s : songs) {
    uint8_t h[0x100];
    Side l, r;
    if (!hasSuffix(lowerCase(s.name), ".str") || s.size < 0x10800 || s.at + s.size > file->size() || !file->read(s.at, h, sizeof h) || !sideAt(h, l) || !sideAt(h + 0x80, r) || l.samples != r.samples) continue;
    RawSound w;
    w.codec = 'd', w.channels = 2, w.rate = int(l.rate), w.count = l.samples, w.offset = s.at + 0x800, w.size = s.size - 0x800, w.block = 0x8000, w.coefAt = s.at + 28, w.coefStep = 0x80;
    if (l.loops) w.loopStart = samplesIn(l.from), w.loopEnd = std::min<int64_t>(l.samples, samplesIn(l.to) + 1);
    const auto name = called.find(int(std::strtol(s.name.c_str(), nullptr, 16)) & 0xFFF);
    tracks.push_back(rawTrack(entry.path, w, name != called.end() ? name->second : titled(entry.path) + " " + s.name.substr(0, s.name.size() - 4)));
    tracks.back().about = "music/" + tracks.back().title;
  }
  return tracks.size() > before;
}

// Krome (Ty the Tasmanian Tiger 2, The Legend of Spyro): samples, turns (0x8000), how large the head is (0x80), both sides' filters 46 bytes apart, the rate at 0x6C.
bool kromeSong(Container& disc, const Entry& entry, std::vector<Track>& tracks) {
  auto file = disc.open(entry);
  uint8_t h[0x80];
  if (!file || !file->read(0, h, sizeof h) || be32(h + 4) != 0x8000 || be32(h + 8) != 0x80) return false;
  const int64_t samples = be32(h), rate = be32(h + 0x6C);
  if (rate < 8000 || rate > 48000 || samples < rate || samples / 14 * 16 > file->size()) return false;
  RawSound r;
  r.codec = 'd', r.channels = 2, r.rate = int(rate), r.count = samples, r.offset = 0x80, r.size = file->size() - 0x80, r.block = 0x8000, r.coefAt = 0x10, r.coefStep = 46;
  tracks.push_back(rawTrack(entry.path, r, titled(entry.path)));
  return true;
}

// A song as two whole files with Nintendo's head, "x.l" and "x.r" (Crash Nitro Kart).
bool dspSides(Container& disc, const Entry& entry, std::vector<Track>& tracks) {
  const Entry* other = disc.find(rightSide(entry.path));
  auto left = disc.open(entry), right = other ? disc.open(*other) : nullptr;
  uint8_t h[0x40], k[0x40];
  Side s, t;
  if (!left || !right || !left->read(0, h, sizeof h) || !right->read(0, k, sizeof k) || !sideAt(h, s) || !sideAt(k, t) || s.samples != t.samples || s.rate != t.rate) return false;
  RawSound r;
  r.codec = 'i', r.channels = 2, r.rate = int(s.rate), r.count = s.samples, r.offset = 0x60, r.size = std::min<int64_t>((int64_t(s.nibbles) + 1) / 2, std::min(left->size(), right->size()) - 0x60), r.coefAt = 28, r.coefStep = 0;
  if (s.loops) r.loopStart = samplesIn(s.from), r.loopEnd = std::min<int64_t>(s.samples, samplesIn(s.to) + 1);
  tracks.push_back(rawTrack(entry.path, r, titled(entry.path)));
  return true;
}

// Kaos Studios' pairs (Rogue Ops), "x.adpcml" and "x.adpcmr": bytes, the last half-byte, the rate (16 bits), from 12 the filters; the sound from 0x40.
bool kaosSides(Container& disc, const Entry& entry, std::vector<Track>& tracks) {
  const Entry* other = disc.find(rightSide(entry.path));
  auto left = disc.open(entry), right = other ? disc.open(*other) : nullptr;
  uint8_t h[0x41], k[0x41];
  if (!left || !right || !left->read(0, h, sizeof h) || !right->read(0, k, sizeof k) || be32(h) != be32(k) || int64_t(be32(h)) > left->size() - 0x40 || int64_t(be32(h)) > right->size() - 0x40) return false;
  const int64_t bytes = be32(h), rate = h[8] << 8 | h[9];
  if (rate < 8000 || rate > 48000 || be32(h + 4) > uint64_t(bytes) * 2 + 16 || h[0x2F] != h[0x40]) return false;
  RawSound r;
  r.codec = 'i', r.channels = 2, r.rate = int(rate), r.count = bytes / 8 * 14, r.offset = 0x40, r.size = bytes, r.coefAt = 12, r.coefStep = 0;
  tracks.push_back(rawTrack(entry.path, r, titled(entry.path)));
  return true;
}

// Criterion's songs on the GameCube (Burnout): "audio/music/*.ulw", nothing but mu-law at 32,000 Hz; "Mono..." and "M..." are the same songs for one speaker.
bool lawSong(Container& disc, const Entry& entry, std::vector<Track>& tracks) {
  const std::string path = lowerCase(entry.path), name = path.substr(path.rfind('/') + 1);
  if (path.find("audio/music/") == std::string::npos || entry.size < 0x10000) return false;
  const size_t from = entry.path.rfind('/') + 1;
  const bool one = name[0] == 'm';
  if (one && (disc.find(entry.path.substr(0, from) + "D" + entry.path.substr(from + 1)) || disc.find(entry.path.substr(0, from) + "S" + entry.path.substr(from + 1)) || disc.find(entry.path.substr(0, from) + "Dolby" + entry.path.substr(std::min(entry.path.size(), from + 4))))) return true;
  RawSound r;
  r.codec = 'z', r.channels = one ? 1 : 2, r.rate = 32000, r.offset = 0, r.size = entry.size / r.channels * r.channels, r.block = 0;
  tracks.push_back(rawTrack(entry.path, r, titled(entry.path)));
  return true;
}

// Every sound in the file that has Nintendo's head, long enough to be a song (`least` seconds).
bool dspInside(Container& disc, const Entry& entry, const std::string& called, std::vector<Track>& tracks, const std::function<bool(int64_t)>& more, double least) {
  auto file = disc.open(entry);
  if (!file) return false;
  constexpr int64_t kBlock = 4 << 20, kHead = 0x40;
  std::vector<uint8_t> block;
  std::vector<Side> sides;
  for (int64_t at = 0; at + 0x60 < file->size(); at += kBlock) {
    if (more && !more(at)) return false;
    const size_t length = size_t(std::min<int64_t>(kBlock + kHead, file->size() - at));
    block.resize(length);
    if (!file->read(at, block.data(), length)) break;
    for (size_t i = 0; i + size_t(kHead) <= length && i < size_t(kBlock); i += 4) {
      // (The rate first: two bytes of it are always nothing.)
      if (block[i + 8] || block[i + 9] || !block[i + 10]) continue;
      Side s;
      if (!sideAt(block.data() + i, s)) continue;
      s.at = at + int64_t(i);
      sides.push_back(s);
      i += 28;
    }
    if (sides.size() > 60000) break;
  }
  const size_t before = tracks.size();
  int number = 0;
  auto filtersAt = [&](int64_t at, int16_t* f) {
    uint8_t b[32] = {};
    file->read(at + 28, b, sizeof b);
    for (int i = 0; i < 16; ++i) f[i] = s16(b + i * 2);
  };
  struct Waiting { RawSound sound; int64_t each, next; int way; };
  std::vector<Waiting> found;
  std::map<int, double> ways;
  int tried = 0;
  for (size_t k = 0; k < sides.size(); ++k) {
    const Side& s = sides[k];
    int own = 0;
    const int64_t bytes = (int64_t(s.nibbles) + 1) / 2;
    const bool twin = k + 1 < sides.size() && sides[k + 1].samples == s.samples && sides[k + 1].rate == s.rate && sides[k + 1].nibbles == s.nibbles;
    const int64_t apart = twin ? sides[k + 1].at - s.at : 0;
    const bool close = twin && apart < 0x400 && apart != 0x4C, behind = twin && apart >= bytes && apart < bytes + 0x9000;
    // (Two heads one turn apart, each in front of its side's first turn: Super Robot Taisen GC.)
    const bool woven = twin && !close && !behind && apart >= 0x400 && apart % 0x400 == 0 && apart * 4 < bytes && (k + 2 >= sides.size() || sides[k + 2].at >= s.at + bytes * 2);
    if (double(s.samples) / s.rate < (close || behind || woven ? least : std::max(least, 15.0))) { k += close || behind || woven; continue; }
    RawSound r;
    r.codec = 'd', r.rate = int(s.rate), r.count = s.samples, r.coefAt = s.at + 28;
    // Where its sound begins: right behind the head(s), or at the next round place where the byte is the one the head names.
    const int64_t end = s.at + (close ? apart : 0) + 0x60;
    int64_t start = -1;
    for (const int64_t unit : {1, 0x20, 0x40, 0x80, 0x100, 0x200, 0x400, 0x800, 0x1000, 0x8000}) {
      const int64_t p = (end + unit - 1) / unit * unit;
      uint8_t b[256];
      if (!file->read(p, b, sizeof b) || b[0] != s.first) continue;
      bool sound = true, any = false;
      for (size_t i = 0; i < sizeof b; i += 8) sound &= b[i] < 0x80, any |= b[i + 3] != 0;
      if (sound && (any || unit == 1)) { start = p; break; }
    }
    if (start < 0) { k += close || behind || woven; continue; }
    if (woven && start == s.at + 0x60) {
      r.channels = 2, r.coefStep = r.block = int(apart), r.skip = 0x60, r.offset = s.at, r.size = (bytes + 0x60 + apart - 1) / apart * apart * 2;
    } else if (behind) {
      r.channels = 2, r.coefStep = int(apart), r.offset = start, r.block = int(apart), r.size = apart + bytes;
    } else if (close) {
      r.channels = 2, r.coefStep = int(apart), r.offset = start;
      // (Acclaim's "AAAp" says it: how long the turns are, how many channels.)
      uint8_t top[8] = {};
      if (s.at >= 8 && file->read(s.at - 8, top, sizeof top) && !std::memcmp(top, "AAAp", 4)) own = top[4] << 8 | top[5];
      else if (tried < 24) {
        int16_t left[16], right[16];
        filtersAt(s.at, left), filtersAt(sides[k + 1].at, right);
        if (std::getenv("DSPSAY")) std::fprintf(stderr, "%s %llx +%llx sound %llx, %u samples\n", entry.path.c_str(), static_cast<long long>(s.at), static_cast<long long>(apart), static_cast<long long>(start), s.samples);
        const size_t had = ways.size();
        turns(*file, start, bytes, left, right, sides[k + 1].first, ways);
        tried += ways.size() > had || had > 0;
      }
      own = own ? own : -1000000;
    } else {
      r.channels = 1, r.offset = start, r.size = bytes;
    }
    if (s.loops) r.loopStart = samplesIn(s.from), r.loopEnd = std::min<int64_t>(s.samples, samplesIn(s.to) + 1);
    if (twin && (close || behind || woven)) ++k;
    found.push_back({r, bytes, k + 1 < sides.size() ? sides[k + 1].at : file->size(), own});
  }
  int way = bestWay(ways);
  if (way && ways[way] / std::max(1, tried) > -0.015) way = 0;
  if (std::getenv("DSPSAY") && way) std::fprintf(stderr, "%s: turns of %x (%.3f)\n", entry.path.c_str(), way, ways[way]);
  for (Waiting& w : found) {
    RawSound& r = w.sound;
    if (w.way) {
      const int64_t block = turnOf(w.way > 0 ? w.way : way, w.each);
      if (!block) continue;
      r.block = int(block), r.size = (w.each + block - 1) / block * block * 2;
      // (The last turn may be only as long as what is left.)
      if (r.offset + r.size > w.next + 7 && block < w.each) r.codec = 'h', r.size = w.each * 2;
    }
    if (r.offset + r.size > file->size()) r.size = file->size() - r.offset;
    if (r.size <= 0 || r.samples() < r.count / 2) continue;
    // (One side alone, or the first of two that follow each other.)
    int16_t own[16];
    filtersAt(r.coefAt - 28, own);
    if ((r.channels == 1 || (r.block >= w.each && !r.skip)) && !belongs(*file, r.offset, w.each, own)) continue;
    tracks.push_back(rawTrack(entry.path, r, called + " " + std::to_string(++number)));
  }
  return tracks.size() > before;
}

void dspStudy(Container& disc) {
  std::vector<uint8_t> block;
  for (const Entry& e : disc.files()) {
    if (e.size < 0x8000 || e.path.find("&&systemdata") != std::string::npos) continue;
    const std::string kind = extensionOf(e.path);
    if (kind == "thp" || kind == "bik" || kind == "h4m" || kind == "sfd" || kind == "vid" || kind == "rel" || kind == "map") continue;
    auto file = disc.open(e);
    if (!file) continue;
    constexpr int64_t kBlock = 4 << 20, kTail = 64;
    struct Table { int64_t at; bool split, head; uint32_t samples, rate; };
    std::vector<Table> tables;
    for (int64_t at = 0; at < file->size() && tables.size() < 20000; at += kBlock - 0x1C) {
      const size_t length = size_t(std::min<int64_t>(kBlock + kTail, file->size() - at));
      block.resize(length);
      if (!file->read(at, block.data(), length)) break;
      for (size_t i = at ? 0x1C : 0; i + 32 <= length && i < size_t(kBlock); i += 2) {
        const uint8_t* p = block.data() + i;
        if (!p[0] && !p[1] && !p[2] && !p[3]) continue;
        const bool pairs = filters(p, false), split = !pairs && filters(p, true);
        if (!pairs && !split) continue;
        uint8_t h[0x1C] = {};
        if (i >= 0x1C) std::memcpy(h, block.data() + i - 0x1C, sizeof h);
        const uint32_t samples = be32(h), nibbles = be32(h + 4), rate = be32(h + 8);
        const bool head = samples > 0 && nibbles > samples && nibbles < uint64_t(samples) * 16 / 14 + 64 && rate >= 4000 && rate <= 48000;
        tables.push_back({at + int64_t(i), split, head, samples, rate});
        i += 30;
      }
    }
    if (tables.empty()) continue;
    size_t split = 0, heads = 0, longer = 0;
    for (const Table& t : tables) split += t.split, heads += t.head, longer += t.head && t.samples / t.rate >= 20;
    std::printf("%s %lld: %zu tables, %zu split, %zu with a head, %zu of 20 s or more\n", e.path.c_str(), static_cast<long long>(e.size), tables.size(), split, heads, longer);
    int shown = 0;
    for (size_t k = 0; k < tables.size() && shown < 5; ++k) {
      if (longer && !(tables[k].head && tables[k].samples / tables[k].rate >= 20)) continue;
      const Table& t = tables[k];
      uint8_t h[0x50] = {};
      const int64_t from = std::max<int64_t>(0, t.at - 0x24);
      file->read(from, h, std::min<size_t>(sizeof h, size_t(file->size() - from)));
      std::printf("   %llx%s", static_cast<long long>(t.at), t.split ? " split" : "");
      if (t.head) std::printf(" %u samples %u Hz %.1f s", t.samples, t.rate, double(t.samples) / t.rate);
      std::printf(" next +%llx |", k + 1 < tables.size() ? static_cast<long long>(tables[k + 1].at - t.at) : 0LL);
      for (int b = 0; b < 0x24; ++b) std::printf("%s%02x", b % 4 ? "" : " ", h[b]);
      std::printf(" | ");
      for (int b = 0x44; b < 0x50; ++b) std::printf("%02x%s", h[b], b % 4 == 3 ? " " : "");
      std::puts("");
      ++shown;
    }
  }
}

} // namespace gamemusic
