// Commodore's disk drive, the 1541 (commodore.cpp): a computer of its own, with a 6502, 2 KB of memory, two interface chips and the
// disk that turns under its head, read bit by bit. Many games send it a program of their own and talk to that over the cable, clock
// for clock; so it is run up to the very clock whenever the console looks at the cable or pulls at it.
#pragma once

#include "mos.h"

// #define DRIVE_TRACE  (for looking into loaders: DTRACE, CTRACE)
#ifdef DRIVE_TRACE
#include <cstdio>
#include <cstdlib>
#endif

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <cstring>
#include <memory>
#include <vector>

namespace gamemusic {
namespace {

struct DriveVia {
  uint8_t port[2], direction[2];
  uint8_t control, edges;          // ACR, PCR
  uint8_t flags, mask;
  uint16_t latch, count, second;   // the first timer's, and where both stood
  uint8_t low;                     // of the second one: its half that waits
  uint64_t base, base2;            // when they stood there
  bool on, on2;                    // they will still say so when they are through
};

struct DriveCore : MosCore {
  uint8_t ram[0x800];
  DriveVia via[2];
  uint8_t head;                    // half tracks, from 2 (track 1) on
  uint8_t byte;                    // what was read last
  uint16_t shift;
  uint8_t ones, bits, zeros;
  bool overflow;                   // a byte is there: the processor's V
  uint32_t place;                  // over the track, in bits
  uint32_t part;                   // cells of the track since the last one (where the drive reads at another speed than it was written)
  uint64_t bitAt;                  // when the next one comes, in quarters of a clock
  uint32_t chance;
  uint8_t pulled;                  // what the console pulls down: 1 data, 2 clock, 4 attention
};

// What the disk holds, half track by half track, as the head sees it.
struct Disk {
  std::vector<uint8_t> tracks[86];
  uint8_t zone[86] = {};
  uint32_t round[86] = {};         // so many bits
  bool any() const { return std::any_of(std::begin(tracks), std::end(tracks), [](const auto& t) { return !t.empty(); }); }
};

// The copying programs see no bytes while a mark passes, so one that is hardly longer than ten ones is not in their files.
// A track full of data without a single mark had one: where many ones stand before a row of the same bytes, most likely.
inline void hiddenMark(Disk& disk, int track) {
  const std::vector<uint8_t> t = disk.tracks[track];
  bool seen[256] = {};
  int kinds = 0;
  for (uint8_t b : t) kinds += !seen[b], seen[b] = true;
  if (kinds < 40) return;  // (a pattern)
  size_t best = 0;
  int most = 0, had = 0;
  for (size_t i = 0; i < t.size(); ++i) {
    const uint8_t next = t[(i + 1) % t.size()];
    if (next & 0x80) continue;
    int ones = 0;
    while (ones < 8 && t[i] >> ones & 1) ++ones;
    bool row = true;
    for (size_t k = 2; k < 5 && row; ++k) row = t[(i + k) % t.size()] == next;
    const int worth = ones + (row ? 8 : 0);
    if (worth > most) most = worth, best = i, had = ones;
  }
  std::vector<uint8_t> out;
  uint32_t bits = 0;
  const auto put = [&](int bit) {
    if (!(bits & 7)) out.push_back(0);
    out.back() |= uint8_t(bit << (7 - (bits & 7))), ++bits;
  };
  for (size_t i = 0; i < t.size(); ++i) {
    for (int k = 7; k >= 0; --k) put(t[i] >> k & 1);
    if (i == best)
      for (int k = had; k < 13; ++k) put(1);
  }
  disk.tracks[track] = out, disk.round[track] = bits;
}

inline int driveZone(int track) { return track < 18 ? 3 : track < 25 ? 2 : track < 31 ? 1 : 0; }

// Where no mark is, nothing says where a byte begins: with every turn it is another place, as the two ends of a track never meet
// exactly.
inline void rounds(Disk& disk) {
  for (int i = 0; i < 86; ++i) {
    const std::vector<uint8_t>& t = disk.tracks[i];
    int ones = 0;
    bool mark = false;
    for (size_t k = 0; k < t.size() * 8 && !mark; ++k) ones = t[k >> 3] >> (7 - (k & 7)) & 1 ? ones + 1 : 0, mark = ones >= 10;
    static const uint32_t whole[] = {50000, 53328, 57136, 61536};
    if (t.empty()) disk.zone[i] = uint8_t(driveZone(i / 2));
    disk.round[i] = t.empty() ? whole[driveZone(i / 2)] : uint32_t(t.size() * 8) - (mark ? 0 : 1);  // (the disk turns under an empty track too)
    if (!mark && t.size() > 100) hiddenMark(disk, i);
  }
}

// Behind the data of a sector there is a gap of ever the same bytes. Where something stands that the drive can't write (three zeros
// in a row), nothing was written, and it was read differently every time: protections look whether it is. Here it becomes nothing.
inline void unwritten(std::vector<uint8_t>& t) {
  const size_t n = t.size();
  for (size_t i = 1; i < n; ++i) {
    if (t[i - 1] != 0xFF || (t[i] & 0xF8) != 0x50 && t[i] != 0x55) continue;
    // (A sector's data: 325 bytes, beginning with the code for 7.)
    if (t[i] >> 6 != 1 || (uint16_t(t[i] << 8 | t[(i + 1) % n]) >> 6) != 0x157) continue;
    // (Eight ones may stand in the data too: only two such bytes are a mark.)
    size_t end = 0;
    while (end < 324 && !(t[(i + end) % n] == 0xFF && t[(i + end + 1) % n] == 0xFF)) ++end;
    if (end < 324) continue;
    while (end < 400 && t[(i + end) % n] != 0xFF) ++end;
    // (Now and then what was heard there looked like a short mark: Gauntlet II.)
    if (end < 340 && t[(i + end + 2) % n] != 0xFF) {
      size_t next = end + 2;
      while (next < 370 && !(t[(i + next) % n] == 0xFF && t[(i + next + 1) % n] == 0xFF && t[(i + next + 2) % n] == 0xFF)) ++next;
      // (What follows is the next sector's head: else that short mark was one.)
      size_t head = next;
      while (head < 390 && t[(i + head) % n] == 0xFF) ++head;
      if (next < 370 && t[(i + head) % n] == 0x52) {
        for (size_t k = std::min<size_t>(end, 325); k < next; ++k) t[(i + k) % n] = 0;
        continue;
      }
    }
    if (end < 330 || end >= 400) continue;
    size_t last = 0;  // (the bit behind the last such row: what follows it may be the next mark)
    int zeros = 0;
    for (size_t k = 323 * 8; k < end * 8; ++k) {
      zeros = t[(i + (k >> 3)) % n] >> (7 - (k & 7)) & 1 ? 0 : zeros + 1;
      if (zeros > 2) last = k + 1;
    }
    // (The next mark is long enough without them: then the whole byte goes. Xenophobe.)
    if (last && t[(i + end) % n] == 0xFF && t[(i + end + 1) % n] == 0xFF) last = (last + 7) & ~size_t(7);
    // (Digital Integration's loader packs 321 bytes behind three of its own: byte 323 is the sum it checks. ATF.)
    // (Where the drive's own filling stands there, two bytes of nothing, it goes too: Ghouls 'n' Ghosts.)
    const bool filling = t[(i + 323) % n] == 0x29 && (t[(i + 324) % n] & 0xFC) == 0x48;
    if (last > 325 * 8)
      for (size_t k = filling ? 323 * 8 : 324 * 8; k < last; ++k) t[(i + (k >> 3)) % n] &= uint8_t(~(0x80 >> (k & 7)));
  }
}

// Which of the drive's own sectors can be read here, a bit for each. (Behind every mark the copy begins a new byte. The first time
// `track` is -1 and learns the number that most heads say: an older track may shine through.)
inline uint32_t soundSectors(const uint8_t* t, size_t size, bool round, int& track) {
  static const auto back = [] {
    std::array<int8_t, 32> b{};
    b.fill(-1);
    const uint8_t code[] = {0x0A, 0x0B, 0x12, 0x13, 0x0E, 0x0F, 0x16, 0x17, 0x09, 0x19, 0x1A, 0x1B, 0x0D, 0x1D, 0x1E, 0x15};
    for (int i = 0; i < 16; ++i) b[code[i]] = int8_t(i);
    return b;
  }();
  auto at = [&](size_t i) { return i < size ? t[i] : round ? t[i % size] : uint8_t(0); };
  auto read = [&](size_t i, int n) {  // the n-th byte of what begins at i, or -1
    const size_t k = i + size_t(n) * 10 / 8;
    const int v = (at(k) << 8 | at(k + 1)) >> (6 - n % 4 * 2) & 0x3FF, high = back[size_t(v >> 5)], low = back[size_t(v & 31)];
    return high < 0 || low < 0 ? -1 : high << 4 | low;
  };
  if (track < 0) {
    std::array<int, 256> heads{};
    for (size_t i = 1; i + 10 < size; ++i)
      if (t[i] == 0x52 && t[i - 1] == 0xFF)
        if (const int v = read(i, 3); v >= 0) ++heads[size_t(v)];
    track = int(std::max_element(heads.begin(), heads.end()) - heads.begin());
  }
  uint32_t sound = 0;
  int sector = -1;
  for (size_t i = round ? 0 : 1; i < (round ? size + 420 : size); ++i) {
    if (at(i) == 0xFF || at(i ? i - 1 : size - 1) != 0xFF) continue;
    const int kind = read(i, 0);
    if (kind == 8) {
      int v[6], sum = 0;
      bool good = true;
      for (int k = 1; k < 6; ++k) v[k] = read(i, k), good = good && v[k] >= 0, sum ^= v[k];
      sector = good && !sum && v[2] < 32 && v[3] == track ? v[2] : -1;
    } else if (kind == 7) {
      int sum = 0;
      bool good = sector >= 0;
      for (int k = 1; k < 258 && good; ++k) {
        const int v = read(i, k);
        good = v >= 0, sum ^= v;
      }
      if (good && !sum) sound |= 1u << sector;
      sector = -1;
    }
  }
  return sound;
}

// A track as a copying program read it, a little more than one turn: from one place to the same place again.
inline std::vector<uint8_t> oneTurn(const uint8_t* t, size_t size, int zone) {
  static const size_t whole[] = {6250, 6666, 7142, 7692};
  const size_t usual = whole[zone];
  // (A mark is a row of ones, and is read a little longer or shorter every time: here it is one byte.)
  std::vector<uint8_t> short_;
  std::vector<uint16_t> at;
  for (size_t i = 0; i < size; ++i)
    if (t[i] != 0xFF || i < 1 || t[i - 1] != 0xFF) short_.push_back(t[i]), at.push_back(uint16_t(i));
  bool any = false;
  for (size_t i = 1; i < short_.size() && !any; ++i) any = short_[i] != short_[0];
  if (!any) return t[0] == 0xFF ? std::vector<uint8_t>(usual, 0xFF) : std::vector<uint8_t>();
  const size_t many = short_.size();
  size_t best = 0, from = 0, length = 0;
  for (size_t by = 100; by + 40 < many && by < 8150; ++by) {
    size_t same = 0, start = 0;
    for (size_t i = 0;; ++i) {
      if (i + by < many && short_[i] == short_[i + by]) {
        if (!same) start = i, same = 1;
        else same += short_[i] != short_[i - 1];  // (long rows of the same say nothing)
        continue;
      }
      if (same > 12) {
        const size_t turn = size_t(at[start + by]) - at[start];
        const bool ends = i + by + 3 >= many, round = turn > usual - usual / 20 && turn < usual + usual / 20;
        const size_t worth = same * (ends ? 4 : 1) * (round ? 2 : 1);
        if (worth > best && turn > 5400 && turn < 8150) best = worth, from = at[start], length = turn;
      }
      same = 0;
      if (i + by >= many) break;
    }
  }
  if (!best) {
    // (Nothing comes twice. Where one byte stands for long, the ends may meet.)
    length = std::min(usual, size);
    std::vector<uint16_t> row(size);
    for (size_t i = 0; i < size;) {
      size_t k = i;
      while (k < size && t[k] == t[i]) ++k;
      for (size_t j = i; j < k; ++j) row[j] = uint16_t(k - i);
      i = k;
    }
    for (size_t i = 0, most = 0; i + length <= size; ++i) {
      const size_t quiet = std::min(row[i], row[i + length - 1]) * (t[i] == t[i + length - 1] ? 2 : 1);
      if (quiet > most) most = quiet, from = i;
    }
    // (A copy that broke off within the first turn has no more than that. Druid II looks at the marks near its beginning.)
    size_t last = size;
    while (last && !t[last - 1]) --last;
    if (last <= length && last >= 300) from = 0;  // (a few bytes: nothing was ever written there. Xenophobe)
  }
  // (Where the drive's own sectors stand, the same head comes again after just one turn. Like data at two places made a shorter one of
  // The Sentinel and Howard the Duck.)
  size_t first = 0, apart = 0;
  for (size_t i = 1; i + 8 < size && !apart; ++i) {
    if (t[i] != 0x52 || t[i - 1] != 0xFF) continue;
    int often = 0;  // (Electronic Arts' track 35 has one and the same small sector many times over.)
    for (size_t k = 1; k + 7 <= size && often < 3; ++k) often += t[k] == 0x52 && t[k - 1] == 0xFF && !std::memcmp(t + i, t + k, 7);
    if (often > 2) continue;
    for (size_t k = i + usual - usual / 12; k < i + usual + usual / 12 && k + 7 <= size && !apart; ++k)
      if (t[k - 1] == 0xFF && !std::memcmp(t + i, t + k, 7)) first = i, apart = k - i;
  }
  if (apart && (length > apart ? length - apart : apart - length) > 24) from = first, length = apart;
  // (And no head may be left outside that isn't inside too. Empty sectors are all alike.)
  if (!apart) {
    std::vector<size_t> heads;
    std::array<uint16_t, 1024> of{};
    auto track = [&](size_t i) { return size_t(t[i + 3] & 3) << 8 | t[i + 4]; };
    for (size_t i = 0; i + 8 < size; ++i)  // (the copy may begin with one)
      if (t[i] == 0x52 && (!i || t[i - 1] == 0xFF)) heads.push_back(i), ++of[track(i)];
    const size_t own = size_t(std::max_element(of.begin(), of.end()) - of.begin());
    auto lost = [&](size_t start, size_t many, size_t room) {  // (at the seam of a true turn a head goes on at the beginning)
      int n = 0;
      for (const size_t h : heads) {
        if (track(h) != own || (h >= start && h + room <= start + many)) continue;
        bool twice = false;
        for (const size_t k : heads) twice |= k >= start && k + room <= start + many && !std::memcmp(t + h, t + k, 7);
        n += !twice;
      }
      return n;
    };
    if (of[own] >= 5 && lost(from, length, 1)) {
      const size_t all = std::min(usual, size);
      size_t good = from;
      int least = lost(from, length, 1);
      for (size_t i = 0; i + all <= size; i += 20)
        if (const int n = lost(i, all, 7); n < least) least = n, good = i;
      if (least < lost(from, length, 1)) from = good, length = all;
    }
  }
  // (Where a sector was read badly the first time and well the second, or the other way round: Encounter, Q-bert.)
  if (from + length <= size) {
    int own = -1;
    const uint32_t copy = soundSectors(t, size, false, own);
    uint32_t here = soundSectors(t + from, length, true, own);
    if (copy & ~here)
      for (size_t i = 0; i + length <= size && (copy & ~here); i += 40) {
        const uint32_t there = soundSectors(t + i, length, true, own);
        if (std::popcount(there) > std::popcount(here)) from = i, here = there;
      }
    // (Or from the mark before one head to the mark before another, when the copy begins and ends in the middle of a sector.)
    if (copy & ~here) {
      std::vector<size_t> marks;
      for (size_t i = 0; i < size; ++i)
        if (t[i] == 0xFF && (!i || t[i - 1] != 0xFF)) marks.push_back(i);
      for (const size_t a : marks)
        for (const size_t b : marks) {
          if (b < a + usual - usual / 12 || b > a + usual + usual / 12) continue;
          const uint32_t there = soundSectors(t + a, b - a, true, own);
          if (std::popcount(there) > std::popcount(here)) from = a, length = b - a, here = there;
        }
    }
  }
  std::vector<uint8_t> out(t + from, t + from + length);
  // (It begins with the mark itself.)
  size_t ones = 0;
  while (ones < out.size() && out[out.size() - 1 - ones] == 0xFF) ++ones;
  std::rotate(out.begin(), out.end() - long(ones), out.end());
  return out;
}

// The loader of V-MAX! stands on its track a few bits beside the count, behind a long row of 5A: the drive has to lose count until it
// comes out right, and a mark of ten ones and more in the loader itself puts the count right again. The program that made the copy
// had counted otherwise, and there it lost the beginning of that mark. The loader's own sums tell where, and that it is right again.
// (The missing ones may be a whole byte: more of them change nothing.)
inline void vmax(std::vector<uint8_t>& t) {
  const size_t n = t.size();
  if (n < 4096) return;
  std::vector<uint8_t> two(t);
  two.insert(two.end(), t.begin(), t.end());
  auto bit = [](const std::vector<uint8_t>& v, size_t i) { return v[i >> 3] >> (7 - (i & 7)) & 1; };
  uint64_t last = 0;
  size_t from = 0;
  for (size_t i = 0; i < n * 8 + 40 && !from; ++i) {
    last = (last << 1 | uint64_t(bit(two, i))) & 0xFFFFFFFFFFull;
    if (last == 0x5A555AFF37ull) from = i + 1;
  }
  if (!from) return;
  // The first of its four pages as the drive would read it.
  auto right = [&](const std::vector<uint8_t>& v) {
    int ones = 0, bits = 0, shift = 0, sum = 0, many = 0;
    for (size_t i = from; i < v.size() * 8; ++i) {
      const int one = bit(v, i);
      shift = shift << 1 | one, ones = one ? ones + 1 : 0;
      if (ones >= 10) { bits = 0; continue; }
      if (++bits < 8) continue;
      sum ^= shift & 0xFF, bits = 0;
      if (++many == 514) return sum == 0;
    }
    return false;
  };
  if (right(two)) return;
  for (size_t at = from / 8 + 1; at < from / 8 + 80; ++at) {
    size_t ones = 0;
    while (ones < at * 8 - from && bit(two, at * 8 - 1 - ones)) ++ones;
    if (ones < 3 || ones > 9 || bit(two, at * 8)) continue;
    std::vector<uint8_t> v(two);
    v.insert(v.begin() + long(at), 0xFF);
    if (!right(v)) continue;
    t.insert(t.begin() + long(at % n), 0xFF);
    return;
  }
}

// A track of one byte over and over behind a single mark (track 36 of Armalyte, Citadel, Blasteroids...). Of the mark the copy has a
// byte or two, at any place of its more than one turn.
inline std::vector<uint8_t> oneByte(const uint8_t* t, size_t n, int zone, size_t most) {
  static const size_t whole[] = {6250, 6666, 7142, 7692};
  size_t changes = 0, mark = n;
  for (size_t i = 0; i + 1 < n; ++i) {
    if (t[i] != t[i + 1] && ++changes > most) return {};
    if (mark < n || t[i] != 0xFF || t[i + 1] == 0xFF || i + 40 > n) continue;
    if (std::all_of(t + i + 15, t + i + 40, [&](uint8_t b) { return b == t[i + 20]; })) mark = i + 1;
  }
  if (mark == n) {
    // (With no mark at all the same byte is read from another bit on now and then, and with every turn: Football Manager 2 waits until it
    // comes out right.)
    const uint8_t one = t[n - 20];
    size_t others = 0;
    for (size_t i = 0; i < n; ++i) {
      bool turned = false;
      for (int k = 0; k < 8 && !turned; ++k) turned = t[i] == uint8_t(one << k | one >> (8 - k));
      others += !turned;
    }
    bool gap = false;
    for (int k = 0; k < 8; ++k) gap |= !(uint8_t(one << k | one >> (8 - k)) & 7);
    if (most <= 6 || others > 30 || gap || one == 0x55 || one == 0xAA || one == 0xFF) return {};
    return std::vector<uint8_t>(whole[zone & 3], one);
  }
  const uint8_t again = t[mark + 20];
  if (again == 0xFF || !again || (changes > 6 && (again == 0x55 || again == 0xAA))) return {};
  std::vector<uint8_t> out(whole[zone & 3], again);
  std::fill(out.begin(), out.begin() + 5, 0xFF);
  return out;
}

// The copying program gave some tracks up on the way, where nothing is written (US Gold's: Ghouls 'n' Ghosts, Out Run Europa): the rest of
// their 8,192 bytes is empty or what it had read of a track before. This many are their own.
inline size_t ownPart(const std::vector<uint8_t>& f, size_t i) {
  const uint8_t* t = f.data() + 0x100 + i * 0x2000;
  size_t own = 0x2000;
  while (own && !t[own - 1]) --own;
  if (own < 300 || own > 0x2000 - 400) own = 0x2000;
  for (size_t k = i - std::min<size_t>(i, 4); k < i; ++k) {
    const uint8_t* u = f.data() + 0x100 + k * 0x2000;
    size_t n = 0x2000;
    while (n && t[n - 1] == u[n - 1]) --n;
    bool seen[256] = {};
    int kinds = 0;
    for (size_t j = n; j < 0x2000; ++j) kinds += !seen[t[j]], seen[t[j]] = true;
    if (n >= 300 && n + 64 <= 0x2000 && kinds >= 16) own = std::min(own, n);
  }
  return own;
}

// Such a track put together again from the sectors it has. Those that are missing stand behind the place where nothing is written.
inline std::vector<uint8_t> mended(const uint8_t* t, size_t own, int zone, int track) {
  static const uint8_t code[] = {0x0A, 0x0B, 0x12, 0x13, 0x0E, 0x0F, 0x16, 0x17, 0x09, 0x19, 0x1A, 0x1B, 0x0D, 0x1D, 0x1E, 0x15};
  static const int sectors[] = {17, 18, 19, 21};
  static const size_t whole[] = {6250, 6666, 7142, 7692};
  const int many = sectors[zone & 3];
  struct Sector { std::vector<uint8_t> head, data; } has[21];
  std::vector<uint8_t> loose;  // (a sector's data whose head is missing)
  int last = -1, id1 = 0, id2 = 0, heads = 0, others = 0;
  size_t until = 0;
  for (size_t i = 1; i + 340 < own; ++i) {
    if (t[i - 1] != 0xFF || t[i] == 0xFF) continue;
    if (t[i] == 0x52) {
      uint8_t v[8];
      bool good = true;
      uint64_t bits = 0;
      int have = 0, n = 0;
      for (size_t k = 0; k < 10; ++k) {
        bits = bits << 8 | t[i + k], have += 8;
        while (have >= 10 && n < 8) {
          const auto high = std::find(code, code + 16, uint8_t(bits >> (have - 5) & 31)), low = std::find(code, code + 16, uint8_t(bits >> (have - 10) & 31));
          good = good && high != code + 16 && low != code + 16;
          v[n++] = uint8_t((high - code) << 4 | (low - code)), have -= 10;
        }
      }
      if (!good || v[0] != 8 || v[2] >= many || (v[1] ^ v[2] ^ v[3] ^ v[4] ^ v[5])) continue;
      if (v[3] != track) { ++others, last = 100; continue; }
      if (others) return {};  // (not first its own and then another's)
      until = i;
      if (last < 0 && !heads && !loose.empty()) has[(v[2] + many - 1) % many].data = loose;
      last = v[2], id2 = v[4], id1 = v[5], ++heads;
      has[last].head.assign(t + i, t + i + 10);
    } else if (t[i] == 0x55 && t[i + 1] >> 6 == 3) {
      size_t end = 325;
      while (end < 360 && i + end < own && t[i + end] != 0xFF) ++end;
      std::vector<uint8_t> data(t + i, t + std::min(i + end, own));
      if (last >= 0 && last < 100 && has[last].data.empty()) has[last].data = std::move(data);
      else if (last < 0 && !heads && loose.empty()) loose = std::move(data);
      last = -1;
    }
  }
  int there = 0;
  for (int i = 0; i < many; ++i) there += !has[i].data.empty();
  if (!heads || !there || there == many || (own == 0x2000 && (others < 3 || until > 5800))) return {};
  std::vector<uint8_t> out;
  auto coded = [&](const std::vector<uint8_t>& in) {
    uint64_t v = 0;
    int have = 0;
    for (const uint8_t b : in) {
      v = v << 10 | uint64_t(code[b >> 4]) << 5 | code[b & 15], have += 10;
      while (have >= 8) out.push_back(uint8_t(v >> (have - 8))), have -= 8;
    }
  };
  for (int i = 0; i < many; ++i) {
    out.insert(out.end(), 5, 0xFF);
    coded({0x08, uint8_t(i ^ track ^ id2 ^ id1), uint8_t(i), uint8_t(track), uint8_t(id2), uint8_t(id1), 0x0F, 0x0F});
    out.insert(out.end(), 9, 0x55), out.insert(out.end(), 5, 0xFF);
    if (!has[i].data.empty()) {
      out.insert(out.end(), has[i].data.begin(), has[i].data.end());
      continue;
    }
    std::vector<uint8_t> data(260, 0);
    data[0] = 7;
    coded(data);
    out[out.size() - 2] = out[out.size() - 1] = 0;  // (Ghouls 'n' Ghosts wants nothing right behind the sum.)
    // (An older one of theirs looks for such a byte there: Zyron.)
    out.insert(out.end(), 8, 0x55), out.insert(out.end(), 2, 0x56), out.insert(out.end(), 10, 0);
  }
  if (out.size() < whole[zone & 3]) out.resize(whole[zone & 3]);
  return out;
}

// One long mark that stands in the copy once, at a place where a turn at the noted speed would have to show it twice: the turn is
// longer, the track is written faster than noted. (Katakis and Blue Angel 69 measure how long the mark on track 36 takes.)
inline bool fasterThanNoted(const uint8_t* t, size_t n, int zone) {
  static const size_t whole[] = {6250, 6666, 7142, 7692};
  size_t at = 0, most = 0, others = 0;
  for (size_t i = 0, run = 0; i <= n; ++i) {
    if (i < n && t[i] == 0xFF) { ++run; continue; }
    if (run > most) others = most, most = run, at = i - run;
    else others = std::max(others, run);
    run = 0;
  }
  return most >= 60 && others < 5 && at > 1 && at >= whole[zone & 3] + 100 && at + most < n;
}

// (The copies count long marks badly: 114 or 124 bytes where the check wants the time of 128.)
inline void longMark(std::vector<uint8_t>& t) {
  size_t at = 0, most = 0;
  for (size_t i = 0, run = 0; i <= t.size(); ++i) {
    if (i < t.size() && t[i] == 0xFF) { ++run; continue; }
    if (run > most) most = run, at = i - run;
    run = 0;
  }
  if (most < 100 || most >= 128 || at + 128 >= t.size()) return;
  std::fill(t.begin() + long(at), t.begin() + long(at + 128), uint8_t(0xFF));
}

inline bool diskOf(const std::vector<uint8_t>& f, Disk& disk) {
  if (f.size() > 0x2100 && !std::memcmp(f.data(), "MNIB-1541-RAW", 13)) {
    for (size_t i = 0; i < 120 && 0x100 + (i + 1) * 0x2000 <= f.size(); ++i) {
      const int half = f[0x10 + i * 2], speed = f[0x11 + i * 2];
      if (half < 2 || half > 85) continue;
      disk.zone[half] = uint8_t(speed & 3);
      // (From track 36 on the drive's own program chooses this speed, by reading past the end of its table; the copy can't tell.)
      const int chosen = half >= 72 ? 2 : speed & 3;
      disk.tracks[half] = oneByte(f.data() + 0x100 + i * 0x2000, 0x2000, chosen, half >= 72 ? 1700 : 6);
      if (!disk.tracks[half].empty()) { disk.zone[half] = uint8_t(chosen); continue; }
      if (half >= 72 && (speed & 3) < 2 && fasterThanNoted(f.data() + 0x100 + i * 0x2000, 0x2000, speed & 3)) {
        disk.tracks[half] = oneTurn(f.data() + 0x100 + i * 0x2000, 0x2000, 2), disk.zone[half] = 2;
        longMark(disk.tracks[half]);
        continue;
      }
      const size_t own = ownPart(f, i);
      if ((own < 6200 || own == 0x2000) && !(half & 1)) {
        disk.tracks[half] = mended(f.data() + 0x100 + i * 0x2000, own, speed & 3, half / 2);
        if (!disk.tracks[half].empty()) { unwritten(disk.tracks[half]); continue; }
      }
      disk.tracks[half] = oneTurn(f.data() + 0x100 + i * 0x2000, 0x2000, speed & 3);
      vmax(disk.tracks[half]);
      unwritten(disk.tracks[half]);
    }
    return disk.any();
  }
  auto wide = [&](size_t i) { return size_t(f[i]) | size_t(f[i + 1]) << 8 | size_t(f[i + 2]) << 16 | size_t(f[i + 3]) << 24; };
  if (f.size() > 0x400 && !std::memcmp(f.data(), "GCR-1541", 8)) {
    for (size_t i = 0; i < std::min<size_t>(f[9], 84); ++i) {
      if (12 + (i + 85) * 4 > f.size()) break;
      const size_t at = wide(12 + i * 4), speed = 12 + (f[9] + i) * 4 + 4 <= f.size() ? wide(12 + (f[9] + i) * 4) : 3;
      if (!at || at + 2 > f.size()) continue;
      const size_t n = size_t(f[at]) | size_t(f[at + 1]) << 8;
      if (at + 2 + n > f.size() || n < 100) continue;
      disk.tracks[i + 2].assign(f.begin() + long(at + 2), f.begin() + long(at + 2 + n)), disk.zone[i + 2] = uint8_t(speed & 3);
    }
    return disk.any();
  }
  // The sectors alone: written out as the drive itself would.
  const int tracks = f.size() == 174848 || f.size() == 175531 ? 35 : f.size() == 196608 || f.size() == 197376 ? 40 : 0;
  if (!tracks) return false;
  static const uint8_t code[] = {0x0A, 0x0B, 0x12, 0x13, 0x0E, 0x0F, 0x16, 0x17, 0x09, 0x19, 0x1A, 0x1B, 0x0D, 0x1D, 0x1E, 0x15};
  static const int sectors[] = {17, 18, 19, 21};
  static const size_t whole[] = {6250, 6666, 7142, 7692};
  const uint8_t id1 = f[0x16500 + 0xA2], id2 = f[0x16500 + 0xA3];
  size_t at = 0;
  for (int track = 1; track <= tracks; ++track) {
    const int zone = driveZone(track), many = sectors[zone];
    std::vector<uint8_t>& out = disk.tracks[track * 2];
    disk.zone[track * 2] = uint8_t(zone);
    auto coded = [&](const std::vector<uint8_t>& in) {
      uint64_t v = 0;
      int have = 0;
      for (const uint8_t b : in) {
        v = v << 10 | uint64_t(code[b >> 4]) << 5 | code[b & 15], have += 10;
        while (have >= 8) out.push_back(uint8_t(v >> (have - 8))), have -= 8;
      }
    };
    const size_t gap = std::clamp<size_t>((whole[zone] - size_t(many) * 354) / size_t(many), 4, 24);
    for (int sector = 0; sector < many; ++sector, at += 256) {
      out.insert(out.end(), 5, 0xFF);
      coded({0x08, uint8_t(sector ^ track ^ id2 ^ id1), uint8_t(sector), uint8_t(track), id2, id1, 0x0F, 0x0F});
      out.insert(out.end(), 9, 0x55);
      out.insert(out.end(), 5, 0xFF);
      std::vector<uint8_t> data{0x07};
      data.insert(data.end(), f.begin() + long(at), f.begin() + long(at + 256));
      uint8_t sum = 0;
      for (size_t i = 1; i < data.size(); ++i) sum ^= data[i];
      data.push_back(sum), data.push_back(0), data.push_back(0);
      coded(data);
      out.insert(out.end(), gap, 0x55);
    }
    while (out.size() < whole[zone]) out.push_back(0x55);
  }
  return true;
}

// The number a track's sectors say they are on (0: none, or not all the same).
inline int saysTrack(const std::vector<uint8_t>& t) {
  static const uint8_t code[] = {0x0A, 0x0B, 0x12, 0x13, 0x0E, 0x0F, 0x16, 0x17, 0x09, 0x19, 0x1A, 0x1B, 0x0D, 0x1D, 0x1E, 0x15};
  int says = 0, times = 0;
  for (size_t i = 1; i + 6 < t.size(); ++i) {
    if (t[i] != 0x52 || t[i - 1] != 0xFF) continue;
    uint64_t v = 0;
    for (size_t k = 0; k < 5; ++k) v = v << 8 | t[i + k];
    const auto high = std::find(code, code + 16, uint8_t(v >> 5 & 31)), low = std::find(code, code + 16, uint8_t(v & 31));
    if (high == code + 16 || low == code + 16) continue;
    const int track = int(high - code) << 4 | int(low - code);
    if (says && track != says) return 0;
    says = track, ++times;
  }
  return times > 4 ? says : 0;
}
// A copy holds whole tracks only. Where two neighbours say they are the same track it was written so wide that it lies between
// them too, and the game looks there (Activision's: The Last Ninja, Maniac Mansion).
inline void wideTracks(Disk& disk) {
  for (size_t i = 3; i + 1 < 86; i += 2) {
    if (!disk.tracks[i].empty() || disk.tracks[i - 1].empty() || disk.tracks[i + 1].empty()) continue;
    const int one = saysTrack(disk.tracks[i - 1]);
    if (one && one == saysTrack(disk.tracks[i + 1])) disk.tracks[i] = disk.tracks[i - 1], disk.zone[i] = disk.zone[i - 1];
  }
}

// A copy begins every track where the disk happened to stand. The factory wrote them all from one place on, and some games look which
// sector passes after a step to the next track (Datasoft's: Hybrid, Bride of Frankenstein): so every track begins with its sector 0.
inline void lineUp(Disk& disk) {
  for (std::vector<uint8_t>& t : disk.tracks) {
    const size_t n = t.size();
    for (size_t i = 0; i < n; ++i) {
      if (t[i] != 0x52 || t[(i + n - 1) % n] != 0xFF) continue;
      // (8, the sum, the sector: the sector is the ten bits from the 21st on.)
      const uint32_t v = uint32_t(t[(i + 2) % n]) << 16 | uint32_t(t[(i + 3) % n]) << 8 | t[(i + 4) % n];
      if ((v >> 10 & 0x3FF) != 0x14A) continue;  // (0A 0A: nought, nought)
      size_t ones = 0;
      while (ones < 40 && t[(i + n - 1 - ones) % n] == 0xFF) ++ones;
      std::rotate(t.begin(), t.begin() + long((i + n - ones) % n), t.end());
      break;
    }
  }
}

// What a drive hears where nothing was written is different every time, and some games look whether it is (Datasoft's: Bruce Lee, and with
// three bytes only: 720 Degrees). A copy holds what was heard once. The drive never writes three zeros in a row: where they stand three
// times close together, or longer ones a little farther apart, nothing was written.
inline void unheard(std::vector<uint8_t>& t) {
  struct Row { size_t least, apart, from, to, many; } rows[] = {{3, 16, 0, 0, 0}, {4, 40, 0, 0, 0}};
  const size_t n = t.size() * 8;
  std::vector<std::pair<size_t, size_t>> nothing;
  // (Some makers write their own code, and three zeros are part of it: there they stand all over the track. Bad Street Brawler.)
  size_t alone = 0;
  for (size_t i = 0, last = 0, before = 0, lone = 0; i < n; ++i) {
    if (!(t[i >> 3] >> (7 - (i & 7)) & 1)) continue;
    if (i - last >= 3) {
      if (last - before > 40) alone += lone, lone = 1;
      else lone = 0;
      before = last;
    }
    last = i + 1;
  }
  const size_t enough = alone >= 30 ? 24 : 3;  // (one a sector may be a seam)
  auto close = [&](Row& r) { if (r.many >= (r.least == 3 ? enough : 3)) nothing.push_back({r.from, r.to}); r.many = 0; };
  for (size_t i = 0, last = 0; i < n; ++i) {
    if (!(t[i >> 3] >> (7 - (i & 7)) & 1)) continue;
    for (Row& r : rows) {
      if (i - last < r.least) continue;
      if (r.many && last > r.to + r.apart) close(r);
      if (!r.many++) r.from = last;
      r.to = i;
    }
    last = i + 1;
  }
  for (Row& r : rows) close(r);
  for (const auto& [from, to] : nothing)
    for (size_t i = from; i < to; ++i) t[i >> 3] &= uint8_t(~(0x80 >> (i & 7)));
}

// A copy holds whole bytes, and a mark of 40 ones became one of 36 to 47: too short or too long for loaders that measure them (V-MAX!). It takes
// place at the very end, as the track isn't one of whole bytes any more afterwards.
inline void marks(Disk& disk) {
  for (int i = 0; i < 86; ++i) {
    std::vector<uint8_t>& t = disk.tracks[i];
    const size_t n = t.size() * 8;
    if (n < 40000 || disk.round[i] != n) continue;
    auto bit = [&](size_t k) { return t[(k % n) >> 3] >> (7 - (k & 7)) & 1; };
    size_t from = 0;  // (begin behind a nought)
    while (from < n && bit(from)) ++from;
    if (from == n) continue;
    std::vector<uint8_t> out(t.size() + 100);
    size_t to = 0;
    auto put = [&](int one) { if (one) out[to >> 3] |= uint8_t(0x80 >> (to & 7)); ++to; };
    for (size_t k = from; k < from + n;) {
      if (!bit(k)) { put(0), ++k; continue; }
      size_t ones = 0;
      while (k + ones < from + n && bit(k + ones)) ++ones;
      k += ones;
      if (to + ones + 48 > out.size() * 8) out.resize(out.size() + 100);
      for (size_t j = ones >= 36 && ones < 48 ? 40 : ones; j; --j) put(1);
    }
    if (to == n) continue;
    out.resize((to + 7) / 8);
    t = std::move(out), disk.round[i] = uint32_t(to);
  }
}

// Between the last mark and V-MAX!'s loader there are thousands of bytes without one, where the copying programs lost or gained a few bits.
// The drive counts from that mark on: so many are put in that the row of 5A before the loader comes out right.
inline void counted(Disk& disk) {
  for (int i = 0; i < 86; ++i) {
    std::vector<uint8_t>& t = disk.tracks[i];
    const size_t n = disk.round[i];
    if (n < 40000 || t.size() * 8 < n) continue;
    auto bit = [&](size_t k) { return t[(k % n) >> 3] >> (7 - (k % n & 7)) & 1; };
    uint64_t last = 0;
    size_t row = 0;
    for (size_t k = n; k < 2 * n + 40 && !row; ++k) {
      last = (last << 1 | uint64_t(bit(k))) & 0xFFFFFFFFFFull;
      if (last == 0x5A555AFF37ull && k >= n + 40) row = k + 1 - 40;
    }
    if (!row) continue;
    auto byte = [&](size_t k) { int v = 0; for (size_t j = 0; j < 8; ++j) v = v << 1 | bit(k + j); return v; };
    while (row > n / 2 && byte(row - 8) == 0x5A) row -= 8;
    size_t mark = row, ones = 0;
    while (mark && row - mark < n && ones < 10) --mark, ones = bit(mark) ? ones + 1 : 0;
    if (ones < 10 || row - mark < 800) continue;
    const size_t more = (8 - (row - mark - 10) % 8) % 8;
    if (!more) continue;
    row %= n;
    std::vector<uint8_t> out((n + more + 7) / 8);
    size_t to = 0;
    auto put = [&](int one) { if (one) out[to >> 3] |= uint8_t(0x80 >> (to & 7)); ++to; };
    for (size_t k = 0; k < n; ++k) {
      for (size_t j = 0; k == row && j < more; ++j) put(bit(row + j));
      put(bit(k));
    }
    t = std::move(out), disk.round[i] = uint32_t(to);
  }
}

inline bool diskFrom(const std::vector<uint8_t>& f, Disk& disk) {
  if (!diskOf(f, disk)) return false;
  if (f[0] == 'M') {
    for (std::vector<uint8_t>& t : disk.tracks) unheard(t);
    lineUp(disk);
  }
  wideTracks(disk);
  rounds(disk);
  if (f[0] == 'M') marks(disk), counted(disk);
  return true;
}

class Drive {
public:
  static constexpr bool kCmos = false, kProgramInRam = false, kExact = true, kShuts = false;
  static constexpr uint16_t kRest = 0x1BF0;

  Drive(DriveCore& core, const Disk& disk, const std::vector<uint8_t>& rom) : s(core), disk_(disk), rom_(rom) {}

  void power() {
    std::memset(static_cast<void*>(&s), 0, sizeof s);
    // (The coils are off at first, and the first step goes by where the head stands to them: from track 18 that led to 19, which on
    // about a hundred copy-protected disks holds nothing the drive's own program can read, while track 17 is an ordinary one.)
    s.sp = 0xFF, s.p = 0x24, s.head = 34, s.chance = 0x1234567;
    for (DriveVia& v : s.via) v.latch = v.count = v.second = 0xFFFF;
    s.pc = uint16_t(get(0xFFFC) | get(0xFFFD) << 8);
  }
  // Another place of the disk, and other chances.
  void turnBy(uint32_t bytes) { s.place += bytes * 8, s.chance = s.chance * 69069 + bytes; s.place %= disk_.round[s.head]; }
  // Up to this clock of its own.
  void to(uint64_t until) {
    // (Nobody has talked to it for a long time and its motor is off: it waits, and nothing changes.)
    if (until > s.clock + 3000000 && !(s.via[1].port[1] & 4)) {
      const uint64_t skip = until - s.clock - 1000000;
      for (DriveVia& v : s.via) v.base += skip, v.base2 += skip;
      s.clock += skip, s.bitAt += skip * 4;
    }
    if (until > s.clock + 16) m6502::run(*this, s, until - 8, static_cast<Watch*>(nullptr));
    // (The last instructions one by one: none that would look at the cable, or pull at it, after that moment.)
    while (!s.lost && s.clock + m6502::kClocks[get8(s.pc)] - 1 <= until) m6502::run(*this, s, s.clock + 1, static_cast<Watch*>(nullptr));
  }
  uint8_t get8(uint16_t a) const { return a & 0x8000 ? rom_[a & 0x3FFF] : s.ram[a & 0x7FF]; }
  bool turning() const { return s.via[1].port[1] & s.via[1].direction[1] & 4; }
  // What it pulls down: 1 data, 2 clock.
  uint8_t pulls() const {
    const DriveVia& v = s.via[0];
    const uint8_t out = uint8_t(v.port[1] | ~v.direction[1]);  // (a pin nobody drives is high)
    const bool heed = bool(s.pulled & 4) != bool(out & 0x10);
    return uint8_t((out & 2 || heed ? 1 : 0) | (out & 8 ? 2 : 0));
  }
  // What it does itself with the cable's lines.
  uint8_t holds() const { return uint8_t((s.via[0].port[1] | ~s.via[0].direction[1]) & 0x1A); }
  void pulled(uint8_t now) {
    DriveVia& v = s.via[0];
    if ((now ^ s.pulled) & 4 && bool(now & 4) == bool(v.edges & 1)) v.flags |= 2;
    s.pulled = now;
  }

  // --- For the processor ---
  bool still() const { return false; }
  bool nmi() {
    // (Before every instruction: what has come under the head by now.)
    const uint64_t now = s.clock * 4;
    while (s.bitAt <= now) bit();
    if (s.overflow) s.overflow = false, s.p |= 0x40;
#ifdef DRIVE_TRACE
    static const long at = std::getenv("DTRACE") ? std::strtol(std::getenv("DTRACE"), nullptr, 16) : -1;
    static int many = 0;
    if (s.pc == at && (!std::getenv("DFROM") || s.clock > std::atof(std::getenv("DFROM")) * 1e6) && many < 400) {
      ++many;
      std::fprintf(stderr, "drive %.4f a %02X x %02X y %02X p %02X head %d place %u:", double(s.clock) / 1e6, s.a, s.x, s.y, s.p, s.head, s.place / 8);
      for (int i = 0; i < 0x20; ++i) std::fprintf(stderr, " %02X", s.ram[(std::getenv("DRAM") ? std::strtol(std::getenv("DRAM"), nullptr, 16) : 0xC8) + i]);
      std::fprintf(stderr, " | %02X %02X %02X %02X\n", s.ram[0x400], s.ram[0x500], s.ram[0x600], s.ram[0x401]);
    }
#endif
    return false;
  }
  bool irq() {
    for (DriveVia& v : s.via) {
      if (v.on && s.clock >= v.base + v.count + 1) under(v);
      if (v.on2 && s.clock >= v.base2 + v.second + 1) v.on2 = false, v.flags |= 0x20;
      if (v.flags & v.mask & 0x7F) return true;
    }
    return false;
  }
  void events() { s.event = kNeverAgain; }
  uint32_t slow(uint16_t) const { return 0; }
  bool nowhere(uint16_t) const { return false; }
  bool ramHere(uint16_t) const { return false; }
  uint16_t ramAt(uint16_t a) const { return a; }
  uint32_t functionAt(uint16_t a) const { return a; }
  uint32_t cartridgeAt(uint16_t a) const { return a; }
  bool soundAt(uint16_t, uint8_t) const { return false; }
  uint64_t mapperNow() const { return 0; }

  uint8_t get(uint16_t a) {
    if (a & 0x8000) return rom_[a & 0x3FFF];
    if (!(a & 0x1800)) return s.ram[a & 0x7FF];
    if ((a & 0x1800) == 0x1800) return viaIn(a >> 10 & 1, a & 15);
    return uint8_t(a >> 8);
  }
  void put(uint16_t a, uint8_t v) {
#ifdef DRIVE_TRACE
    static const long watched = std::getenv("DWATCH") ? std::strtol(std::getenv("DWATCH"), nullptr, 16) : -1;
    if (long(a) == watched) std::fprintf(stderr, "wrote %.4f %02X at pc %04X head %d\n", double(s.clock) / 1e6, v, s.pc, s.head);
#endif
    if (a & 0x8000) return;
    if (!(a & 0x1800)) s.ram[a & 0x7FF] = v;
    else if ((a & 0x1800) == 0x1800) viaOut(a >> 10 & 1, a & 15, v);
  }

private:
  DriveCore& s;
  const Disk& disk_;
  const std::vector<uint8_t>& rom_;

  void under(DriveVia& v) {
    v.flags |= 0x40;
    if (v.control & 0x40) {
      const uint64_t round = uint64_t(v.latch) + 2, first = v.base + v.count + 2;
      v.base = first + (s.clock - std::min(s.clock, first)) / round * round, v.count = v.latch;
    } else {
      v.on = false;
    }
  }
  uint16_t first(const DriveVia& v) const { return uint16_t(v.count - (s.clock - std::min(s.clock, v.base))); }

  uint8_t viaIn(int which, int r) {
    DriveVia& v = s.via[which];
    switch (r) {
      case 0: {
        uint8_t in = 0;
        if (!which) {
          const uint8_t low = uint8_t(s.pulled | pulls());
          in = uint8_t((low & 1 ? 1 : 0) | (low & 2 ? 4 : 0) | (s.pulled & 4 ? 0x80 : 0) | 0x1A);
        } else {
          catchUp();
          in = uint8_t(0x7F | (s.ones >= 10 ? 0 : 0x80));
          in &= uint8_t(~0x10);  // (the disk is not to be written on)
        }
        return uint8_t((v.port[1] & v.direction[1]) | (in & ~v.direction[1]));
      }
      case 1:
        v.flags &= uint8_t(~2);
        [[fallthrough]];
      case 15: {
        if (which) catchUp();
        const uint8_t in = which ? s.byte : 0xFF;
        return uint8_t((v.port[0] & v.direction[0]) | (in & ~v.direction[0]));
      }
      case 2: return v.direction[1];
      case 3: return v.direction[0];
      case 4: v.flags &= uint8_t(~0x40); if (v.on && s.clock >= v.base + v.count + 1) under(v), v.flags &= uint8_t(~0x40); return uint8_t(first(v));
      case 5: return uint8_t(first(v) >> 8);
      case 6: return uint8_t(v.latch);
      case 7: return uint8_t(v.latch >> 8);
      case 8: v.flags &= uint8_t(~0x20); return uint8_t(v.second - (s.clock - std::min(s.clock, v.base2)));
      case 9: return uint8_t(uint16_t(v.second - (s.clock - std::min(s.clock, v.base2))) >> 8);
      case 11: return v.control;
      case 12: return v.edges;
      case 13: irq(); return uint8_t((v.flags & 0x7F) | (v.flags & v.mask & 0x7F ? 0x80 : 0));
      case 14: return uint8_t(v.mask | 0x80);
      default: return 0;
    }
  }
  void viaOut(int which, int r, uint8_t x) {
    DriveVia& v = s.via[which];
    switch (r) {
      case 0: {
        if (which) {
          catchUp();
          // The head stands where the motor's four coils hold it: half a track further in or out when the next one is switched on.
          // (Without the disk's motor they are off.)
          if (x & 4) {
            const int by = (x - (s.head - 2)) & 3;
            if (by & 1) moves(by == 1 ? 1 : -1);
          }
        }
        v.port[1] = x;
        break;
      }
      case 1: v.flags &= uint8_t(~2); v.port[0] = x; break;
      case 15: v.port[0] = x; break;
      case 2: v.direction[1] = x; break;
      case 3: v.direction[0] = x; break;
      case 4: case 6: v.latch = uint16_t((v.latch & 0xFF00) | x); break;
      case 5: v.latch = uint16_t((v.latch & 0xFF) | x << 8), v.count = v.latch, v.base = s.clock + 1, v.on = true, v.flags &= uint8_t(~0x40); break;
      case 7: v.latch = uint16_t((v.latch & 0xFF) | x << 8), v.flags &= uint8_t(~0x40); break;
      case 8: v.low = x; break;
      case 9: v.second = uint16_t(v.low | x << 8), v.base2 = s.clock + 1, v.on2 = true, v.flags &= uint8_t(~0x20); break;
      case 11: v.control = x; break;
      case 12: v.edges = x; break;
      case 13: v.flags &= uint8_t(~x); break;
      case 14: if (x & 0x80) v.mask |= x & 0x7F; else v.mask &= uint8_t(~x); break;
      default: break;
    }
  }
  void moves(int by) {
    const uint32_t was = disk_.round[s.head];
    s.head = uint8_t(std::clamp(int(s.head) + by, 2, 85));
    const uint32_t now = disk_.round[s.head];
    s.place = uint32_t(uint64_t(s.place) * now / was) % now;
  }
  void catchUp() { while (s.bitAt <= s.clock * 4) bit(); }
  // The next bit under the head.
  void bit() {
    static const uint8_t each[] = {16, 15, 14, 13};
    const uint32_t reads = each[s.via[1].port[1] >> 5 & 3], written = each[disk_.zone[s.head] & 3];
    if (!(s.via[1].port[1] & 4)) { s.bitAt = std::max(s.bitAt + reads, s.clock * 4 + 1); return; }
    const std::vector<uint8_t>& t = disk_.tracks[s.head];
    auto next = [&] {
      if (s.place >= disk_.round[s.head]) s.place = 0;
      const bool one = !t.empty() && t[s.place >> 3] >> (7 - (s.place & 7)) & 1;
      ++s.place, ++s.part;
      return one;
    };
    bool one = false;
    if (reads == written) {
      s.bitAt += reads, one = next();
    } else {
      // At another speed than the track was written with: it counts anew from each one it hears, and over the long ways between two
      // it is sometimes a bit out. (V-MAX! makes it lose count of the bytes that way, until they come out right. One speed beside
      // the right one it is never out over two zeros: Bubble Bobble, Contra and Arkanoid count on that.)
      static const int8_t shaky[] = {-1, -1, 0, 0, 0, 0, 1, 1};
      s.chance = s.chance * 1103515245u + 12345u;
      const int off = shaky[s.chance >> 16 & 7];
      const uint32_t before = s.zeros * reads, until = before + reads + reads / 2;
      uint32_t took = reads;
      while (!one && int((s.part + 1) * written) + off < int(until)) {
        one = next();
        if (one) took = std::max(s.part * written, before + 1) - before;
      }
      s.bitAt += took;
    }
    if (one) s.part = 0;
    // (Where nothing is written for long, the drive hears what is not there.)
    if (one) s.zeros = 0;
    else if (++s.zeros > 3) {
      s.chance = s.chance * 1103515245u + 12345u;
      if ((s.chance >> 16 & 7) == 0) {
        // (Its clock follows what it hears: afterwards it may be a bit before or behind.)
        one = true, s.zeros = s.part = 0;
        const int by = s.chance >> 20 & 3;
        if (by == 1 && s.place) --s.place;
        if (by == 2) ++s.place;
      }
    }
    s.shift = uint16_t(s.shift << 1 | (one ? 1 : 0));
    if (one) { if (s.ones < 255) ++s.ones; }
    else s.ones = 0;
    if (s.ones >= 10) { s.bits = 0; return; }
    if (++s.bits < 8) return;
    s.bits = 0;
    DriveVia& v = s.via[1];
    if ((v.edges & 0xE0) != 0xC0) s.byte = uint8_t(s.shift);  // (writing? then nothing is read, and nothing is written either)
    if ((v.edges & 0x0E) == 0x0E) s.overflow = true;
    v.flags |= 2;
  }
};

}  // namespace
}  // namespace gamemusic
