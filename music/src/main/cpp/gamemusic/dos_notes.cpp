// The kinds of files DOS games keep their notes in: MIDI and its relatives of Miles (XMI), HMI (HMI, HMP), id (MUS)
// and Creative (CMF), all turned into one list of events in time.
#include "dos_songs.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "internal.h"

namespace gamemusic {

namespace {

constexpr double kRate = OplSong::kRate;
constexpr int64_t kLongest = int64_t(20 * 60 * kRate);

uint32_t big32(const uint8_t* p) { return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3]; }

struct Reader {
  const uint8_t* p;
  const uint8_t* end;
  bool bad = false;
  uint8_t byte() { if (p >= end) { bad = true; return 0; } return *p++; }
  uint8_t peek() const { return p < end ? *p : 0; }
  void skip(size_t n) { if (size_t(end - p) < n) bad = true, p = end; else p += n; }
  uint32_t number() {  // MIDI's: seven bits a byte, the high ones first
    uint32_t v = 0;
    for (int i = 0; i < 5; ++i) {
      const uint8_t b = byte();
      v = v << 7 | (b & 127);
      if (!(b & 128)) return v;
    }
    bad = true;
    return v;
  }
};

struct Tick { int64_t tick; int order; NoteEvent event; };

// Which sound card this plays as, for songs that say which tracks are for whom (Apogee's EMIDI).
constexpr int kEmidiAdlib = 7, kEmidiBlaster = 4;

// One track of plain MIDI events. `tempo` gets the tempo changes, `marks` the loop's marks (controllers 116 / 117, 110 / 111).
struct TrackRules { bool durations = false; bool hmi = false; };

bool readTrack(Reader r, int64_t from, std::vector<Tick>& out, std::vector<std::pair<int64_t, uint32_t>>* tempo, int64_t& last, int64_t& loopStart, int64_t& loopEnd,
               TrackRules rules) {
  int64_t tick = from;
  uint8_t status = 0;
  std::vector<Tick> own;
  uint32_t wanted = 0, barred = 0;
  bool chosen = false;
  bool closed = false;
  int64_t openAt = -1, shutAt = -1;
  int order = int(out.size());
  while (r.p < r.end && !r.bad) {
    tick += r.number();
    if (r.bad || tick > (int64_t(1) << 40)) return false;
    uint8_t b = r.peek();
    if (rules.hmi && b == 0xFE) {
      // HMI's own remarks.
      if (size_t(r.end - r.p) < 5) break;
      const uint8_t kind = r.p[1];
      r.skip(kind == 0x10 ? size_t(r.p[4]) + 9 : kind == 0x15 ? 8 : 4);
      continue;
    }
    if (b == 0xFE && r.end - r.p >= 3 && r.p[1] <= 5) {
      // Origin's remarks (Wing Commander): marks, and where the game could go on from here.
      static constexpr uint8_t sizes[6] = {5, 3, 5, 4, 5, 6};
      r.skip(sizes[r.p[1]]);
      continue;
    }
    if (b == 0xFE && r.end - r.p >= 3 && r.p[1] == 0xFF) { r.skip(3); continue; }
    if (b == 0xFF) {
      r.byte();
      const uint8_t kind = r.byte();
      const uint32_t size = r.number();
      if (kind == 0x51 && size == 3 && tempo && r.end - r.p >= 3) tempo->push_back({tick, uint32_t(r.p[0]) << 16 | uint32_t(r.p[1]) << 8 | r.p[2]});
      if (kind == 0x2F) { closed = true; break; }
      r.skip(size);
      continue;
    }
    if (b == 0xF0 || b == 0xF7) {
      r.byte();
      r.skip(r.number());
      continue;
    }
    if (b >= 0xF0) { r.byte(); continue; }
    if (b & 128) status = r.byte();
    if (!(status & 128)) return false;
    const uint8_t kind = status >> 4, channel = status & 15;
    const uint8_t a = r.byte();
    if (a & 128) return false;
    uint8_t c = 0;
    if (kind != 12 && kind != 13) { c = r.byte(); if (c & 128) return false; }
    if (r.bad) return false;
    if (kind == 8 || kind == 9 || kind == 11 || kind == 12 || kind == 14) {
      if (kind == 11 && (a == 110 || a == 111) && !rules.hmi) {
        // EMIDI: a track for these cards only, or not for these.
        if (c < 32) (a == 110 ? wanted : barred) |= 1u << c;
        if (a == 110) chosen = chosen || c != 127;
        if (c == 127 && a == 110) wanted = ~0u;
      } else if (kind == 11 && rules.hmi && a == 110) {
        if (openAt < 0) openAt = tick;
      } else if (kind == 11 && rules.hmi && a == 111) {
        if (c == 0x80 || c == 0x7F || c == 0 || c > 1) shutAt = tick;
      } else if (kind == 11 && !rules.hmi && a == 116) {
        if (openAt < 0) openAt = tick;
      } else if (kind == 11 && !rules.hmi && a == 117) {
        shutAt = tick;
      } else {
        own.push_back({tick, order++, {0, kind, channel, a, c}});
        if (rules.durations && kind == 9) {
          const uint32_t length = r.number();
          own.push_back({tick + length, order++, {0, 8, channel, a, 0}});
        }
      }
    }
  }
  if (chosen && !(wanted & (1u << kEmidiAdlib | 1u << kEmidiBlaster))) own.clear();
  if (barred & (1u << kEmidiAdlib | 1u << kEmidiBlaster)) own.clear();
  if (openAt >= 0 && shutAt > openAt) {
    loopStart = loopStart < 0 ? openAt : std::min(loopStart, openAt);
    loopEnd = std::max(loopEnd, shutAt);
  }
  last = std::max(last, tick);
  out.insert(out.end(), own.begin(), own.end());
  return closed || !own.empty();
}

// From ticks to samples.
std::shared_ptr<NoteSong> timed(std::string kind, std::vector<Tick>& ticks, std::vector<std::pair<int64_t, uint32_t>> tempo, double division, int64_t last, int64_t loopStart, int64_t loopEnd) {
  std::stable_sort(ticks.begin(), ticks.end(), [](const Tick& a, const Tick& b) { return a.tick != b.tick ? a.tick < b.tick : a.order < b.order; });
  std::stable_sort(tempo.begin(), tempo.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
  auto song = std::make_shared<NoteSong>();
  song->kind = std::move(kind);
  size_t t = 0;
  int64_t tickAt = 0;
  double sampleAt = 0, each = 500000.0 / 1e6 / division * kRate;
  const auto place = [&](int64_t tick) {
    while (t < tempo.size() && tempo[t].first <= tick) {
      sampleAt += double(tempo[t].first - tickAt) * each, tickAt = tempo[t].first;
      if (tempo[t].second) each = tempo[t].second / 1e6 / division * kRate;
      ++t;
    }
    return int64_t(std::llround(sampleAt + double(tick - tickAt) * each));
  };
  for (Tick& e : ticks) {
    e.event.at = place(e.tick);
    if (e.event.at > kLongest) break;
    if (e.event.kind == 9 && e.event.b) ++song->notes;
    song->events.push_back(e.event);
  }
  // (The loop's own places, by going through the tempo again.)
  const auto placeAgain = [&](int64_t tick) { t = 0, tickAt = 0, sampleAt = 0, each = 500000.0 / 1e6 / division * kRate; return place(tick); };
  song->length = std::min(kLongest, std::max<int64_t>(placeAgain(last), song->events.empty() ? 0 : song->events.back().at));
  if (loopStart >= 0 && loopEnd > loopStart) {
    song->loopStart = placeAgain(loopStart), song->loopEnd = placeAgain(loopEnd);
    if (song->loopEnd - song->loopStart < kRate) song->loopStart = song->loopEnd = -1;
  }
  return song->notes ? song : nullptr;
}

} // namespace

// --- MIDI ----------------------------------------------------------------------------------------------------------

size_t midiSize(const uint8_t* b, size_t size) {
  if (size < 22 || std::memcmp(b, "MThd", 4) != 0 || big32(b + 4) < 6 || big32(b + 4) > 64) return 0;
  const int format = b[8] << 8 | b[9], tracks = b[10] << 8 | b[11];
  if (format > 2 || tracks == 0 || tracks > 256) return 0;
  size_t at = 8 + big32(b + 4);
  for (int i = 0; i < tracks; ++i) {
    if (at + 8 > size || std::memcmp(b + at, "MTrk", 4) != 0) return i ? std::min(at, size) : 0;
    const size_t length = big32(b + at + 4);
    if (length > size - at - 8) return size;
    at += 8 + length;
  }
  return at;
}

std::shared_ptr<NoteSong> midiSong(const uint8_t* b, size_t size) {
  if (!midiSize(b, size)) return nullptr;
  const int tracks = b[10] << 8 | b[11];
  int division = b[12] << 8 | b[13];
  std::vector<Tick> ticks;
  std::vector<std::pair<int64_t, uint32_t>> tempo;
  int64_t last = 0, loopStart = -1, loopEnd = -1;
  size_t at = 8 + big32(b + 4);
  const bool chain = (b[8] << 8 | b[9]) == 2;
  for (int i = 0; i < tracks && at + 8 <= size && std::memcmp(b + at, "MTrk", 4) == 0; ++i) {
    const size_t length = std::min<size_t>(big32(b + at + 4), size - at - 8);
    readTrack({b + at + 8, b + at + 8 + length}, chain ? last : 0, ticks, &tempo, last, loopStart, loopEnd, {});
    at += 8 + length;
  }
  double per = division;
  if (division & 0x8000) {  // (ticks by film time)
    per = double(256 - (division >> 8)) * (division & 255) / 2;
    tempo.clear();
  }
  return per > 0 ? timed("MIDI", ticks, std::move(tempo), per, last, loopStart, loopEnd) : nullptr;
}

// --- Miles' XMI ------------------------------------------------------------------------------------------------------

// Where the songs of an XMI file lie (its FORM XMID pieces), and the file's length in `whole`.
std::vector<std::pair<size_t, size_t>> xmiParts(const uint8_t* b, size_t size, size_t& whole) {
  std::vector<std::pair<size_t, size_t>> parts;
  whole = 0;
  if (size < 32 || std::memcmp(b, "FORM", 4) != 0) return parts;
  const auto forms = [&](size_t from, size_t to) {
    while (from + 12 <= to && std::memcmp(b + from, "FORM", 4) == 0 && std::memcmp(b + from + 8, "XMID", 4) == 0) {
      const size_t length = big32(b + from + 4);
      if (length < 4 || from + 8 + length > size) break;
      parts.emplace_back(from, length + 8);
      from += 8 + length + (length & 1);
      whole = std::min(from, size);
      if (from + 4 <= to && b[from] == 0 && std::memcmp(b + from + 1, "FOR", 3) == 0) ++from;
    }
  };
  if (std::memcmp(b + 8, "XDIR", 4) == 0) {
    size_t at = 8 + big32(b + 4);
    at += at & 1;
    if (at + 12 > size || std::memcmp(b + at, "CAT ", 4) != 0) {
      // (Some leave the odd byte out.)
      at = 8 + big32(b + 4);
      if (at + 12 > size || std::memcmp(b + at, "CAT ", 4) != 0) return parts;
    }
    forms(at + 12, std::min<size_t>(size, at + 8 + size_t(big32(b + at + 4)) + 2));
  } else if (std::memcmp(b + 8, "XMID", 4) == 0) {
    forms(0, std::min<size_t>(size, size_t(big32(b + 4)) + 8));
  }
  return parts;
}

std::shared_ptr<NoteSong> xmiSong(const uint8_t* b, size_t size) {  // one FORM XMID
  size_t at = 12;
  const uint8_t *from = nullptr, *to = nullptr;
  while (at + 8 <= size) {
    const size_t length = std::min<size_t>(big32(b + at + 4), size - at - 8);
    if (std::memcmp(b + at, "EVNT", 4) == 0) from = b + at + 8, to = from + length;
    at += 8 + length;
    if (at < size && (length & 1) && b[at] == 0) ++at;
  }
  if (!from) return nullptr;
  auto song = std::make_shared<NoteSong>();
  song->kind = "XMI";
  constexpr double each = kRate / 120.0;
  struct Loop { const uint8_t* back; int left; int64_t tick; size_t events; };
  std::vector<Loop> loops;
  std::vector<Tick> ticks;
  Reader r{from, to};
  int64_t tick = 0, last = 0, loopStart = -1, loopEnd = -1;
  int order = 0;
  size_t steps = 0;
  while (r.p < r.end && !r.bad && loopEnd < 0 && double(tick) * each < double(kLongest) && ++steps < 4000000) {
    while (r.p < r.end && !(r.peek() & 128)) {
      const uint8_t d = r.byte();
      tick += d;
      if (d != 127) break;
    }
    if (r.p >= r.end) break;
    if (!(r.peek() & 128)) continue;
    const uint8_t status = r.byte();
    last = std::max(last, tick);
    if (status == 0xFF) {
      const uint8_t kind = r.byte();
      const uint32_t length = r.number();
      if (kind == 0x2F) break;
      r.skip(length);
      continue;
    }
    if (status >= 0xF0) { r.skip(r.number()); continue; }
    const uint8_t kind = status >> 4, channel = status & 15, a = r.byte();
    if (a & 128) return nullptr;
    const uint8_t c = kind == 12 || kind == 13 ? 0 : r.byte();
    if (kind == 9) {
      const uint32_t length = r.number();
      ticks.push_back({tick, order++, {0, 9, channel, a, uint8_t(c & 127)}});
      if (c) ticks.push_back({tick + std::max<uint32_t>(length, 1), order++, {0, 8, channel, a, 0}});
      last = std::max(last, tick + int64_t(std::min<uint32_t>(length, 120 * 20)));
    } else if (kind == 11 && a == 116) {
      if (loops.size() < 4) loops.push_back({r.p, c, tick, ticks.size()});
    } else if (kind == 11 && a == 117) {
      if (loops.empty()) continue;
      Loop& l = loops.back();
      if (c < 64) { loops.pop_back(); continue; }
      if (l.left == 0 || l.left >= 127) {
        if (tick > l.tick) loopStart = l.tick, loopEnd = tick;
        break;
      }
      if (--l.left > 0 && tick > l.tick) r.p = l.back;
      else loops.pop_back();
    } else if (kind == 11 || kind == 12 || kind == 14) {
      ticks.push_back({tick, order++, {0, kind, channel, a, c}});
    }
  }
  std::stable_sort(ticks.begin(), ticks.end(), [](const Tick& x, const Tick& y) { return x.tick != y.tick ? x.tick < y.tick : x.order < y.order; });
  for (Tick& e : ticks) {
    e.event.at = std::llround(double(e.tick) * each);
    if (e.event.kind == 9 && e.event.b) ++song->notes;
    song->events.push_back(e.event);
  }
  song->length = std::llround(double(loopEnd > 0 ? loopEnd : last) * each);
  if (loopEnd > 0) {
    song->loopStart = std::llround(double(loopStart) * each), song->loopEnd = song->length;
    if (song->loopEnd - song->loopStart < kRate) song->loopStart = song->loopEnd = -1;
  }
  return song->notes ? song : nullptr;
}

// --- HMI -------------------------------------------------------------------------------------------------------------

size_t hmpSize(const uint8_t* b, size_t size) {
  if (size < 0x310 || std::memcmp(b, "HMIMIDIP", 8) != 0) return 0;
  const uint32_t tracks = le32(b + 0x30);
  if (tracks == 0 || tracks > 64) return 0;
  size_t at = std::memcmp(b + 8, "013195", 6) == 0 ? 0x388 : 0x308;
  for (uint32_t i = 0; i < tracks; ++i) {
    if (at + 12 > size) return 0;
    const uint32_t length = le32(b + at + 4);
    if (length < 12 || length > size - at) return 0;
    at += length;
  }
  return at;
}

std::shared_ptr<NoteSong> hmpSong(const uint8_t* b, size_t size) {
  if (!hmpSize(b, size)) return nullptr;
  const uint32_t tracks = le32(b + 0x30);
  const double beats = le32(b + 0x38) ? le32(b + 0x38) : 120;
  size_t at = std::memcmp(b + 8, "013195", 6) == 0 ? 0x388 : 0x308;
  std::vector<Tick> ticks;
  int64_t last = 0, loopStart = -1, loopEnd = -1;
  int order = 0;
  for (uint32_t i = 0; i < tracks; ++i) {
    const uint32_t length = le32(b + at + 4);
    Reader r{b + at + 12, b + at + length};
    at += length;
    int64_t tick = 0;
    while (r.p < r.end && !r.bad) {
      // (Its numbers are written the other way round: the low bits first, the last byte marked.)
      uint32_t d = 0;
      for (int k = 0; k < 5; ++k) {
        const uint8_t x = r.byte();
        d |= uint32_t(x & 127) << (7 * k);
        if (x & 128) break;
      }
      tick += d;
      const uint8_t status = r.byte();
      if (status == 0xFF) {
        const uint8_t kind = r.byte(), more = r.byte();
        if (kind == 0x2F) break;
        r.skip(more);
        continue;
      }
      if (!(status & 128) || status >= 0xF0) break;
      const uint8_t kind = status >> 4, channel = status & 15, a = r.byte();
      const uint8_t c = kind == 12 || kind == 13 ? 0 : r.byte();
      if (r.bad) break;
      if (kind == 11 && a == 110) loopStart = loopStart < 0 ? tick : std::min(loopStart, tick);
      else if (kind == 11 && a == 111) loopEnd = std::max(loopEnd, tick);
      else if (kind == 8 || kind == 9 || kind == 11 || kind == 12 || kind == 14) ticks.push_back({tick, order++, {0, kind, channel, uint8_t(a & 127), uint8_t(c & 127)}});
    }
    last = std::max(last, tick);
  }
  return timed("HMP", ticks, {{0, uint32_t(1000000)}}, beats, last, loopStart, loopEnd);
}

size_t hmiSize(const uint8_t* b, size_t size) {
  if (size < 0x100 || std::memcmp(b, "HMI-MIDISONG061595", 18) != 0) return 0;
  const uint32_t tracks = le16(b + 0xE4), table = le32(b + 0xE8);
  if (tracks == 0 || tracks > 64 || table + tracks * 4 > size) return 0;
  // (Its length stands nowhere: to the last track's end.)
  size_t to = 0;
  for (uint32_t i = 0; i < tracks; ++i) to = std::max<size_t>(to, le32(b + table + i * 4));
  if (to + 0x5B > size || std::memcmp(b + to, "HMI-MIDITRACK", 13) != 0) return 0;
  for (size_t p = to + le32(b + to + 0x57); p + 3 <= size && p < to + (1 << 20); ++p) if (b[p] == 0xFF && b[p + 1] == 0x2F && b[p + 2] == 0) return p + 3;
  return size;
}

std::shared_ptr<NoteSong> hmiSong(const uint8_t* b, size_t size) {
  if (!hmiSize(b, size)) return nullptr;
  const uint32_t tracks = le16(b + 0xE4), table = le32(b + 0xE8);
  const double beats = le16(b + 0xD4) ? le16(b + 0xD4) : 120;
  std::vector<Tick> ticks;
  int64_t last = 0, loopStart = -1, loopEnd = -1;
  for (uint32_t i = 0; i < tracks; ++i) {
    const size_t at = le32(b + table + i * 4);
    if (at + 0x5B > size || std::memcmp(b + at, "HMI-MIDITRACK", 13) != 0) continue;
    const size_t data = at + le32(b + at + 0x57);
    if (data >= size) continue;
    const size_t to = i + 1 < tracks && le32(b + table + (i + 1) * 4) > data ? std::min<size_t>(size, le32(b + table + (i + 1) * 4)) : size;
    readTrack({b + data, b + to}, 0, ticks, nullptr, last, loopStart, loopEnd, {true, true});
  }
  return timed("HMI", ticks, {{0, uint32_t(1000000)}}, beats, last, loopStart, loopEnd);
}

// --- id's MUS ----------------------------------------------------------------------------------------------------------

size_t musSize(const uint8_t* b, size_t size) {
  if (size < 20 || std::memcmp(b, "MUS\x1A", 4) != 0) return 0;
  const size_t whole = size_t(le16(b + 4)) + le16(b + 6);
  return le16(b + 6) >= 16 && whole <= size ? whole : 0;
}

std::shared_ptr<NoteSong> musSong(const uint8_t* b, size_t size) {
  const size_t whole = musSize(b, size);
  if (!whole) return nullptr;
  Reader r{b + le16(b + 6), b + whole};
  std::vector<Tick> ticks;
  int64_t tick = 0;
  int order = 0;
  uint8_t loud[16];
  std::fill(loud, loud + 16, uint8_t(127));
  bool ended = false;
  while (!r.bad && !ended && r.p < r.end) {
    const uint8_t head = r.byte();
    const int kind = head >> 4 & 7;
    uint8_t ch = head & 15;
    ch = ch == 15 ? 9 : ch >= 9 ? uint8_t(ch + 1) : ch;
    const auto put = [&](int k, int a, int c) { ticks.push_back({tick, order++, {0, uint8_t(k), ch, uint8_t(a & 127), uint8_t(c & 127)}}); };
    switch (kind) {
      case 0: put(8, r.byte(), 0); break;
      case 1: {
        const uint8_t n = r.byte();
        if (n & 128) loud[head & 15] = r.byte() & 127;
        put(9, n & 127, loud[head & 15]);
        break;
      }
      case 2: { const int v = r.byte() * 64; put(14, v & 127, v >> 7); break; }
      case 3: { const uint8_t c = r.byte(); put(11, c == 10 ? 120 : c == 11 ? 123 : c == 14 ? 121 : 123, 0); break; }
      case 4: {
        const uint8_t c = r.byte(), v = r.byte();
        static const uint8_t to[10] = {0, 0, 1, 7, 10, 11, 91, 93, 64, 67};
        if (c == 0) put(12, v, 0);
        else if (c < 10) put(11, to[c], std::min<int>(v, 127));
        break;
      }
      case 6: ended = true; break;
      default: r.bad = true;
    }
    if (head & 128) tick += r.number();
  }
  return timed("MUS", ticks, {{0, uint32_t(1000000)}}, 140, tick, -1, -1);
}

// --- Creative's CMF ------------------------------------------------------------------------------------------------------

std::shared_ptr<NoteSong> cmfSong(const uint8_t* b, size_t size, size_t* whole) {
  if (size < 0x30 || std::memcmp(b, "CTMF", 4) != 0) return nullptr;
  const int version = le16(b + 4);
  const size_t tones = le16(b + 6), music = le16(b + 8);
  const int speed = le16(b + 12);
  const int count = version <= 0x100 ? b[0x24] : le16(b + 0x24);
  if (speed < 18 || speed > 5000 || count <= 0 || count > 128 || tones + size_t(count) * 16 > size || music >= size) return nullptr;
  auto bank = std::make_shared<OplBank>();
  for (int i = 0; i < 128; ++i) {
    const uint8_t* q = b + tones + size_t(i % count) * 16;
    OplPatch p;
    for (int k = 0; k < 5; ++k) p.pair[0].mod[size_t(k)] = q[k * 2], p.pair[0].car[size_t(k)] = q[k * 2 + 1];
    p.pair[0].link = q[10] & 15;
    bank->patches[i] = p;
  }
  bank->stereo = false;
  std::vector<Tick> ticks;
  Reader r{b + music, b + size};
  int64_t tick = 0;
  uint8_t status = 0;
  int order = 0;
  int shift[16] = {};
  bool ended = false;
  while (!r.bad && r.p < r.end) {
    tick += r.number();
    uint8_t x = r.peek();
    if (x & 128) status = r.byte();
    if (status == 0xFF) {
      const uint8_t kind = r.byte();
      if (kind == 0x2F) { r.byte(); ended = true; break; }
      r.skip(r.number());
      continue;
    }
    if (!(status & 128) || status >= 0xF0) break;
    const uint8_t kind = status >> 4, channel = status & 15, a = r.byte();
    const uint8_t c = kind == 12 || kind == 13 ? 0 : r.byte();
    if (kind == 11 && (a == 0x68 || a == 0x69)) {
      shift[channel] = a == 0x68 ? c : -int(c);
      const int bend = std::clamp(8192 + shift[channel] * 8192 / 128 / 2, 0, 16383);
      ticks.push_back({tick, order++, {0, 14, channel, uint8_t(bend & 127), uint8_t(bend >> 7)}});
    } else if (kind == 8 || kind == 9 || kind == 11 || kind == 12) {
      ticks.push_back({tick, order++, {0, kind, channel, uint8_t(a & 127), uint8_t(c & 127)}});
    }
  }
  if (whole) *whole = size_t(r.p - b);
  if (!ended && ticks.size() < 16) return nullptr;
  auto song = timed("CMF", ticks, {{0, uint32_t(1000000)}}, speed, tick, -1, -1);
  if (song) song->bank = bank, song->drumMode = true;
  return song;
}

// --- MicroProse's songs for the AdLib ----------------------------------------------------------------------------------------

// How many instruments, 24 bytes each (eleven registers as in CMF), then MIDI events, their waits counted in the screen's 70 pictures
// a second. Every channel has an instrument of the song's, the tenth too. (As their driver does it: X-COM's AMUSIC.COM.)
std::shared_ptr<NoteSong> microproseSong(const uint8_t* b, size_t size) {
  if (size < 64) return nullptr;
  const size_t count = size_t(le16(b));
  if (count < 1 || count > 64 || 2 + count * 24 + 16 > size) return nullptr;
  auto bank = std::make_shared<OplBank>();
  for (size_t i = 0; i < count; ++i) {
    const uint8_t* q = b + 2 + i * 24;
    for (int k = 13; k < 24; ++k) if (q[k]) return nullptr;
    OplPatch p;
    for (int k = 0; k < 5; ++k) p.pair[0].mod[size_t(k)] = q[k * 2], p.pair[0].car[size_t(k)] = q[k * 2 + 1];
    // (Loudness counts upwards here, and which way the two are joined is the other way round than on the chip.)
    p.pair[0].mod[1] = uint8_t((q[2] & 0xC0) | (-q[2] & 63)), p.pair[0].car[1] = 0;
    p.pair[0].link = (q[10] ^ 1) & 15;
    bank->patches[int(i)] = p;
  }
  bank->levels = OplBank::Levels::Micro;
  std::vector<Tick> ticks;
  Reader r{b + 2 + count * 24, b + size};
  int64_t tick = 0;
  uint8_t status = 0;
  int order = 0, used = 0;
  while (!r.bad && r.p < r.end) {
    tick += r.number();
    if (r.peek() & 128) status = r.byte();
    if (status == 0xFF) {
      if (r.byte() == 0x2F) break;
      r.skip(r.number());
      continue;
    }
    if (!(status & 128) || status >= 0xF0) return nullptr;
    const uint8_t kind = status >> 4, channel = status & 15, a = r.byte();
    const uint8_t c = kind == 12 || kind == 13 ? 0 : r.byte();
    if (r.bad) break;
    used |= 1 << channel;
    ticks.push_back({tick, order++, {0, kind, channel, uint8_t(a & 127), uint8_t(c & 127)}});
  }
  // (Our player has the drums on the tenth channel: what stands there goes to one that is free.)
  if (used >> 9 & 1) for (int k = 0; k < 16; ++k) if (!(used >> k & 1)) { for (Tick& t : ticks) if (t.event.channel == 9) t.event.channel = uint8_t(k); break; }
  auto song = timed("MicroProse", ticks, {{0, uint32_t(998773)}}, 70, tick, -1, -1);
  if (song) song->bank = bank;
  return song;
}

} // namespace gamemusic
