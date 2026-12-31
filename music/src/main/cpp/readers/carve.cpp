// Sound files a game keeps inside its own data files, without a list this app could read: each kind that says how long
// it is can be found by how it begins.
#include "psadpcm.h"
#include "readers.h"

#include <algorithm>
#include <cstring>
#include <vector>

namespace gamemusic {

namespace {

constexpr int64_t kLeast = 64 << 10;  // shorter ones are effects; music is what is looked for

// Sega's sequences and their instruments (Dreamcast), one behind the other without a name: from the first to the end of both.
// Several songs in a row share the instruments behind them (Sentimental Graffiti 2: fifteen, then two banks) or those of the
// bundle before them, `bundle` bytes long (Sister Princess: 42).
int64_t segaPair(Source& file, int64_t at, const uint8_t* h, int64_t bundle = 0) {
  const bool notesFirst = !std::memcmp(h, "SMSB", 4);
  int64_t place = at, size = bundle ? bundle : int64_t(le32(h + 8)), whole = 0;
  if (le32(h + 4) > 4 || size < 0x20 || (!bundle && size > (8 << 20))) return 0;
  const auto until = [&](int64_t end) { return std::min(end, file.size()) - at; };
  for (int units = 1; units < 200; ++units) {
    uint8_t next[0x1000];
    const int64_t from = place + (size & ~int64_t(3)), room = std::min<int64_t>(sizeof next, file.size() - from);
    if (room < 16 || !file.read(from, next, size_t(room))) return whole;
    int64_t i = 0;
    while (i + 16 <= room && std::memcmp(next + i, "SMSB", 4) && std::memcmp(next + i, "SMPB", 4)) i += 4;
    if (i + 16 > room) return whole;
    const bool notes = !std::memcmp(next + i, "SMSB", 4);
    place = from + i, size = le32(next + i + 8);
    if (le32(next + i + 4) > 4 || size < 0x20 || size > (8 << 20) || place + size - at > (24 << 20)) return whole;
    if (bundle) {
      if (!notes) return whole;
      whole = until(place + size + 32);
      continue;
    }
    if (!notesFirst) {
      // (Banks, then songs: until the next bank.)
      if (!notes && whole) return whole;
      if (notes) whole = until(place + size + 32);
      continue;
    }
    if (notes && whole) return whole;
    if (!notes) whole = until(place + size + 32);
  }
  return whole;
}

// The whole length of the sound file that begins here, 0 when there is none. `h` holds at least 64 bytes.
int64_t lengthAt(Source& file, int64_t at, const uint8_t* h, const char*& kind) {
  auto is = [&](int from, const char* text) { return std::memcmp(h + from, text, std::strlen(text)) == 0; };
  switch (h[0]) {
    case 'R':
      if (is(0, "RIFF") && is(8, "WAVE")) {
        const uint16_t codec = le16(h + 20);
        kind = is(12, "fmt ") && (codec == 0x270 || codec == 0xFFFE) ? ".at3" : ".wav";
        return int64_t(le32(h + 4)) + 8;
      }
      if (is(0, "RIFX") && is(8, "WAVE")) return kind = ".wem", int64_t(be32(h + 4)) + 8;
      if (is(0, "RSTM")) return kind = ".brstm", be16(h + 4) == 0xFEFF ? int64_t(be32(h + 8)) : 0;
      break;
    case 'C':
      if (is(0, "CSTM") && le16(h + 4) == 0xFEFF) return kind = ".bcstm", le32(h + 12);
      if (is(0, "CWAV") && le16(h + 4) == 0xFEFF && le16(h + 6) == 0x40) return kind = ".bcwav", le32(h + 12);
      if (is(0, "CSAR") && le16(h + 4) == 0xFEFF && le16(h + 6) == 0x40) return kind = ".bcsar", le32(h + 12);
      break;
    case 'F':
      if (is(0, "FSAR") && (be16(h + 4) == 0xFEFF ? be16(h + 6) : le16(h + 6)) == 0x40) return kind = ".bfsar", be16(h + 4) == 0xFEFF ? int64_t(be32(h + 12)) : int64_t(le32(h + 12));
      if (is(0, "FSTM")) return kind = ".bfstm", be16(h + 4) == 0xFEFF ? int64_t(be32(h + 12)) : int64_t(le32(h + 12));
      if (is(0, "FSB5")) return kind = ".fsb", (le32(h + 4) ? 60 : 64) + int64_t(le32(h + 12)) + le32(h + 16) + le32(h + 20);
      if (is(0, "FSB4") && le32(h + 4) < 100000) return kind = ".fsb", 48 + int64_t(le32(h + 8)) + le32(h + 12);
      if (is(0, "FSB3") && le32(h + 4) < 100000) return kind = ".fsb", 24 + int64_t(le32(h + 8)) + le32(h + 12);
      break;
    case 'S':
      if (is(0, "SShd") && is(32, "SSbd")) return kind = ".ads", 40 + int64_t(le32(h + 36));
      if (is(0, "Svag") && le32(h + 8) >= 4000 && le32(h + 8) <= 48000) return kind = ".svag", 0x800 + int64_t(le32(h + 4));
      if (is(0, "SCHl") && le32(h + 4) < 0x200) {
        // Electronic Arts: a sound, or a song in short pieces.
        EaWalk first;
        const int64_t end = eaWalk(file, at, file.size(), first, 1);
        if (!end) break;
        if (first.channels >= 2 && first.pieces[0].seconds < 40) {
          EaWalk all;
          const int64_t last = eaWalk(file, at, file.size(), all);
          double seconds = 0;
          for (const EaPiece& p : all.pieces) seconds += p.seconds;
          if (all.pieces.size() >= 4 && seconds < 30.0 * double(all.pieces.size())) return kind = ".mus", last - at;
        }
        return kind = ".asf", end - at;
      }
      if (is(0, "SMLT") && le32(h + 4) <= 4 && le32(h + 8) >= 1 && le32(h + 8) <= 128) {
        // Sega's bundle for the Dreamcast's sound chip: a table says where its parts lie.
        std::vector<uint8_t> table(size_t(le32(h + 8)) * 32);
        if (!file.read(at + 32, table.data(), table.size())) break;
        int64_t end = 0;
        bool songs = false, tones = false;
        for (size_t i = 0; i < table.size(); i += 32) {
          const uint32_t from = le32(&table[i + 16]), size = le32(&table[i + 20]);
          if (table[i] != 'S') return 0;
          if (from == 0xFFFFFFFFu || size == 0xFFFFFFFFu) continue;
          end = std::max(end, int64_t(from) + size);
          songs |= !std::memcmp(&table[i], "SMSB", 4), tones |= !std::memcmp(&table[i], "SMPB", 4);
        }
        if (end > (32 << 20)) return 0;
        if (const int64_t whole = tones && !songs ? segaPair(file, at, h, end) : 0) return kind = ".msp", whole;
        return kind = ".mlt", end;
      }
      if (is(0, "SMPB")) return kind = ".msp", segaPair(file, at, h);
      if (is(0, "SMSB")) return kind = ".msp", segaPair(file, at, h);
      if (is(0, "SGXD") && is(16, "WAVE") && le32(h + 4) < (8 << 20)) return kind = ".sgd", int64_t(le32(h + 4)) + (le32(h + 12) & 0x7FFFFFFF);
      break;
    case 'V':
      if ((is(0, "VAGp") || is(0, "VAGi")) && be32(h + 16) <= 96000 && be32(h + 12) < (200u << 20)) return kind = ".vag", 48 + int64_t(be32(h + 12)) * (is(0, "VAGi") ? 2 : 1);
      break;
    case 'M':
      if (is(0, "MSF") && h[3] >= 1 && be32(h + 4) < 16 && be32(h + 8) >= 1 && be32(h + 8) <= 8 && be32(h + 16) <= 96000) return kind = ".msf", 64 + int64_t(be32(h + 12));
      break;
    case 'W':
      if (is(0, "WBND")) {
        // The last of its five parts holds the sound.
        int64_t end = 0;
        for (int i = 0; i < 5; ++i) end = std::max(end, int64_t(le32(h + (le32(h + 4) <= 1 ? 8 : 12) + i * 8)) + le32(h + (le32(h + 4) <= 1 ? 12 : 16) + i * 8));
        return kind = ".xwb", end;
      }
      break;
    case 'N':
      // Namco's sound container (Super Smash Bros. Ultimate, Tekken): a song is an AUDIINDX one, a bank holds effects.
      if (is(0, "NUS3") && is(8, "AUDIINDX")) return kind = ".nus3audio", int64_t(le32(h + 4)) + 8;
      // Its older one, a song each (Tekken 5, Ridge Racer).
      if (is(0, "NPSF") && le32(h + 12) >= 1 && le32(h + 12) <= 2 && le32(h + 16) <= 0x1000 && le32(h + 24) >= 8000 && le32(h + 24) <= 48000 && le32(h + 8) < (100u << 20))
        return kind = ".npsf", int64_t(le32(h + 16)) + (int64_t(le32(h + 8)) + 0x7FF) / 0x800 * 0x800 * le32(h + 12);
      break;
    case 'O':
      if (is(0, "OggS") && h[4] == 0 && (h[5] & 2)) {
        // Page after page until the one marked as the last.
        int64_t to = at;
        for (int pages = 0; pages < 200000; ++pages) {
          uint8_t page[27 + 255];
          if (!file.read(to, page, 27) || std::memcmp(page, "OggS", 4) != 0 || (page[26] && !file.read(to + 27, page + 27, page[26]))) break;
          to += 27 + page[26];
          for (int i = 0; i < page[26]; ++i) to += page[27 + i];
          if (page[5] & 4) break;
        }
        return kind = ".ogg", to - at;
      }
      break;
    case 0x10:
      return le32(h) == 16 && le32(h + 4) == 16 ? blockedLength(file, at, h, kind) : 0;
    case 0x80: {
      // CRI ADX: its length follows from the count of samples.
      const uint32_t header = be16(h + 2), samples = be32(h + 12), rate = be32(h + 8);
      if (h[1] != 0 || h[4] < 2 || h[4] > 4 || h[5] != 18 || h[6] != 4 || h[7] == 0 || h[7] > 8 || rate < 8000 || rate > 48000 || header < 0x14 || header > 0x1000) break;
      uint8_t mark[6];
      if (!file.read(at + header - 2, mark, 6) || std::memcmp(mark, "(c)CRI", 6) != 0) break;
      return kind = ".adx", int64_t(header) + 4 + int64_t((samples + 31) / 32) * 18 * h[7];
    }
    default:
      break;
  }
  return 0;
}

bool mayBegin(uint8_t c) { return c == 'R' || c == 'C' || c == 'F' || c == 'S' || c == 'V' || c == 'M' || c == 'W' || c == 'O' || c == 'N' || c == 0x10 || c == 0x80; }

} // namespace

bool arcStreamRange(Source& file, int64_t& from, int64_t& to) {
  uint8_t h[0x38];
  if (file.size() < int64_t(sizeof h) || !file.read(0, h, sizeof h) || le32(h) != 0x98765432u || le32(h + 4) != 0xABCDEFu) return false;
  const int64_t stream = int64_t(le32(h + 8)) | int64_t(le32(h + 12)) << 32, files = int64_t(le32(h + 16)) | int64_t(le32(h + 20)) << 32;
  if (stream < int64_t(sizeof h) || files <= stream || files > file.size()) return false;
  from = std::max(from, stream);
  to = std::min(to < 0 ? file.size() : to, files);
  return from < to;
}

bool arcStreamRange(Container& container, const Entry& entry, int64_t& from, int64_t& to) {
  auto file = container.open(entry);
  return file && arcStreamRange(*file, from, to);
}

namespace {

// Super Smash Bros. Ultimate's data.arc keeps its songs ("stream" files) unpacked, one after another, before
// everything else: from one song's head to the next, a few bytes read each (anything else between them is passed by).
std::vector<std::string> arcSongs(Source& file, const Entry& entry, const std::function<bool(int64_t bytes)>& more, int64_t from, int64_t to) {
  std::vector<std::string> names;
  std::vector<uint8_t> window;
  for (int64_t at = from; at + 16 <= to;) {
    if (more && !more(at - from)) return names;
    uint8_t h[16];
    if (!file.read(at, h, sizeof h)) break;
    if (std::memcmp(h, "NUS3", 4) == 0) {
      const int64_t size = int64_t(le32(h + 4)) + 8;
      if (size < 16 || at + size > to) break;
      if (std::memcmp(h + 8, "AUDIINDX", 8) == 0 && size >= kLeast) {
        char place[64];
        std::snprintf(place, sizeof place, "/@%012lld-%lld", static_cast<long long>(at), static_cast<long long>(size));
        names.push_back(entry.path + place + ".nus3audio");
        if (names.size() >= 8000) return names;
      }
      at += size;
      continue;
    }
    // The next song: a little padding, or something else first.
    const size_t span = size_t(std::min<int64_t>(1 << 20, to - at));
    window.resize(span);
    if (!file.read(at, window.data(), span)) break;
    size_t next = span;
    for (size_t i = 4; i + 4 <= span; i += 4) if (std::memcmp(window.data() + i, "NUS3", 4) == 0) { next = i; break; }
    at += int64_t(next == span ? span - 3 : next);
  }
  return names;
}

} // namespace

std::vector<std::string> carve(Container& container, const Entry& entry, const std::function<bool(int64_t bytes)>& more, PsFinder* raw, int64_t from, int64_t to, NoteFinder* notes) {
  {
    auto file = container.open(entry);
    int64_t first = from, last = to;
    if (file && !raw && !notes && arcStreamRange(*file, first, last)) return arcSongs(*file, entry, more, first, last);
  }
  std::vector<std::string> names;
  auto file = container.open(entry);
  if (!file) return names;
  constexpr size_t kBlock = 4 << 20, kTail = 64;
  std::vector<uint8_t> block;
  int64_t skip = 0;  // inside something found already
  if (to < 0 || to > file->size()) to = file->size();
  for (int64_t at = from; at + int64_t(kTail) < to; at += kBlock) {
    if (more && !more(at - from)) return names;
    // (What may be wrong about its size hides nothing from the other finder.)
    if (skip >= at + int64_t(kBlock) && !raw && !notes) continue;
    const size_t length = size_t(std::min<int64_t>(kBlock + kTail, to - at));
    block.resize(length);
    if (!file->read(at, block.data(), length)) continue;
    if (raw) raw->feed(at, block.data(), std::min(length, kBlock) & ~size_t(0x7FF));
    if (notes) for (size_t i = 0; i + kTail < length && i < kBlock; i += 16) if (block[i] == 'B' || block[i] == 'W' || block[i] == 'I' || block[i] == 1 || block[i] == 3) notes->look(entry.path, at + int64_t(i), block.data() + i);
    // Files lie on at least a 4-byte boundary in an archive. Only Ogg files are packed without any gap (Sonic Mania, Dead Cells).
    auto ogg = [&](size_t i) { return block[i] == 'O' && block[i + 1] == 'g' && block[i + 2] == 'g' && block[i + 3] == 'S' && block[i + 4] == 0 && (block[i + 5] & 2); };
    for (size_t i = skip > at ? size_t((skip - at) & ~int64_t(3)) : 0; i + kTail < length && i < kBlock; i += 4) {
      size_t found = 0;
      for (size_t p = i; p < i + 4 && p + kTail <= length; ++p) {
        if (at + int64_t(p) < skip || (p == i ? !mayBegin(block[p]) : !ogg(p))) continue;
        const char* kind = "";
        const int64_t size = lengthAt(*file, at + int64_t(p), block.data() + p, kind);
        if (size < kLeast || at + int64_t(p) + size > file->size()) continue;
        char place[64];
        std::snprintf(place, sizeof place, "/@%012lld-%lld", static_cast<long long>(at + int64_t(p)), static_cast<long long>(size));
        // (After 4,000 only what is large: Darksiders keeps 8,400 spoken lines in front of its songs.)
        if (names.size() < 4000 || size >= (300 << 10)) names.push_back(entry.path + place + kind);
        if (names.size() >= 8000) return names;
        skip = at + int64_t(p) + size;
        found = 1;
        break;
      }
      if (!found) continue;
      if (skip >= at + int64_t(kBlock)) break;
      i = size_t((skip - at) & ~int64_t(3)) - 4;
    }
  }
  if (raw) raw->close();
  return names;
}

} // namespace gamemusic
