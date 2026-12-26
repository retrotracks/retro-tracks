// Saturn music by the game's own sound driver (see saturn_music.h).
//
// The sound side of a Saturn: a 68000 at 11.2896 MHz with 512 KB of sound memory, and the SCSP sound chip at 0x100000,
// making 44,100 samples a second: 256 CPU cycles a sample. Sega's standard driver (SDDRVS.TSK) is loaded at 0; it
// starts at 0x1000 with its stack at 0xA000. The main CPU talks to it through the sound memory:
//   0x500  the area map: 8 bytes an area: (kind << 4 | number), start (3 bytes), 0x80 once it is there, size (3 bytes);
//          kinds 0 tone bank, 1 sequence bank, 2 DSP program, 3 DSP memory; 0xFF ends it. The banks go from 0xB000,
//          anywhere: the driver finds the instruments' samples from where their bank is.
//   0x700  eight command blocks of 16 bytes: command, 0, then its values. 0x01 start a song (control, sequence bank,
//          song), 0x05 volume (control, volume), 0x87 mixer (tone bank, mixer). Commands there at the start are carried
//          out. (As a ripped .ssf leaves them: learned from kingshriek's NiGHTS rip on Zophar's.)
// A sequence bank: u16 songs, u32 places. A song: u16 resolution, u16 tempo changes, u16 where its notes begin, u16
// tempo loop; tempo changes of 8 bytes (u32 steps, u32 microseconds a beat); then the notes, one track for all 16
// channels (Misty De Meo's seq2mid tells how they are kept). A tone bank: u16 places of its mixers, velocity curves,
// envelopes and LFOs, then of each voice; a voice: 4 bytes and 32-byte layers holding the chip's slot settings, the
// sample's place in the bank among them.
#include "saturn_music.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <set>

#include "saturn_scsp.h"
extern "C" {
#include "m68k.h"
}

namespace gamemusic {

namespace {

constexpr int kCyclesPerSample = 256;
constexpr int kMemory = 512 << 10;
constexpr int64_t kLargest = int64_t(4) << 20;  // bigger files are films and streams, not banks

uint16_t u16(const uint8_t* p) { return uint16_t(p[0] << 8 | p[1]); }

std::string upper(std::string s) {
  for (char& c : s) c = char(std::toupper(static_cast<unsigned char>(c)));
  return s;
}
std::string baseOf(const std::string& path) {
  const size_t slash = path.find_last_of('/');
  return slash == std::string::npos ? path : path.substr(slash + 1);
}
std::string stemOf(const std::string& path) {
  std::string name = baseOf(path);
  const size_t dot = name.find_last_of('.');
  if (dot != std::string::npos && dot > 0) name.resize(dot);
  if (const size_t semi = name.find(';'); semi != std::string::npos) name.resize(semi);
  return upper(name);
}
std::string kindOf(const std::string& path) {
  std::string name = upper(baseOf(path));
  if (const size_t semi = name.find(';'); semi != std::string::npos) name.resize(semi);
  const size_t dot = name.find_last_of('.');
  return dot == std::string::npos ? std::string() : name.substr(dot + 1);
}

// Sega's PRS (an LZ77 of theirs): null when it is not that.
std::shared_ptr<std::vector<uint8_t>> unprs(const std::vector<uint8_t>& in, size_t limit = size_t(8) << 20) {
  auto out = std::make_shared<std::vector<uint8_t>>();
  out->reserve(in.size() * 3);
  size_t i = 0;
  unsigned bits = 0, left = 0;
  auto bit = [&](bool& ok) {
    if (!left) {
      if (i >= in.size()) return ok = false, 0u;
      bits = in[i++], left = 8;
    }
    const unsigned b = bits & 1;
    bits >>= 1, --left;
    return b;
  };
  for (bool ok = true;;) {
    const unsigned literal = bit(ok);
    if (!ok) return nullptr;
    if (literal) {
      if (i >= in.size()) return nullptr;
      out->push_back(in[i++]);
      continue;
    }
    const unsigned longer = bit(ok);
    if (!ok) return nullptr;
    int64_t offset;
    size_t count;
    if (longer) {
      if (i + 2 > in.size()) return nullptr;
      const unsigned d = in[i] | in[i + 1] << 8;
      i += 2;
      if (d == 0) break;
      offset = int64_t(d >> 3) - 8192;
      count = d & 7;
      if (count == 0) {
        if (i >= in.size()) return nullptr;
        count = size_t(in[i++]) + 1;
      } else {
        count += 2;
      }
    } else {
      const unsigned hi = bit(ok), lo = bit(ok);
      if (!ok || i >= in.size()) return nullptr;
      count = (hi << 1 | lo) + 2;
      offset = int64_t(in[i++]) - 256;
    }
    if (-offset > int64_t(out->size()) || out->size() + count > limit) return nullptr;
    for (size_t k = 0; k < count; ++k) out->push_back((*out)[out->size() + size_t(offset)]);
  }
  return out;
}

// A file of the disc, unpacked when it is a PRS one. Kept while the container is open.
std::shared_ptr<std::vector<uint8_t>> fileBytes(Container& container, const std::string& path) {
  const std::string key = "saturn file " + path;
  {
    std::lock_guard lock(container.noteLock);
    if (auto found = container.notes.find(key); found != container.notes.end()) return std::static_pointer_cast<std::vector<uint8_t>>(found->second);
  }
  const Entry* entry = container.find(path);
  auto source = entry ? container.open(*entry) : nullptr;
  if (!source || source->size() <= 0 || source->size() > kLargest) return nullptr;
  auto bytes = std::make_shared<std::vector<uint8_t>>(size_t(source->size()));
  if (!source->read(0, bytes->data(), bytes->size())) return nullptr;
  if (kindOf(path) == "PRS") {
    auto unpacked = unprs(*bytes);
    if (!unpacked) return nullptr;
    bytes = unpacked;
  }
  std::lock_guard lock(container.noteLock);
  container.notes[key] = bytes;
  return bytes;
}
void forget(Container& container, const std::string& path) {
  std::lock_guard lock(container.noteLock);
  container.notes.erase("saturn file " + path);
}

// --- Banks ---

bool knownResolution(unsigned r) {
  for (unsigned k : {24u, 30u, 48u, 60u, 96u, 120u, 192u, 240u, 360u, 384u, 480u, 960u}) if (r == k) return true;
  return false;
}

// A song's notes walked through: how many steps to the end, where the loop is, how many notes.
struct Walk {
  bool ok = false;
  int64_t end = 0, loopFrom = -1, loopTo = -1;  // steps
  int notes = 0;
  size_t last = 0;  // the bank's bytes it reaches
};

Walk walk(const uint8_t* b, size_t size, size_t song) {
  Walk w;
  if (song + 8 > size) return w;
  const size_t base = song + u16(b + song + 4);
  if (base >= size) return w;
  int64_t t = 0, lastOff = 0, gateExtra = 0;
  std::vector<std::pair<size_t, int>> calls;  // (where to come back to, events left)
  std::vector<int64_t> loops;
  size_t p = base;
  for (int guard = 0; guard < 2000000; ++guard) {
    if (p >= size) return w;
    w.last = std::max(w.last, p);
    const uint8_t s = b[p];
    bool counted = true;
    if (s < 0x80) {
      if (p + 5 > size) return w;
      const int64_t gate = (s & 0x40 ? 256 : 0) + b[p + 3] + gateExtra;
      gateExtra = 0;
      lastOff = std::max(lastOff, t + gate), ++w.notes;
      t += (s & 0x20 ? 256 : 0) + b[p + 4];
      p += 5;
    } else if ((s >= 0xA0 && s <= 0xBF)) {
      if (p + 4 > size) return w;
      t += b[p + 3], p += 4;
    } else if (s >= 0xC0 && s <= 0xEF) {
      if (p + 3 > size) return w;
      t += b[p + 2], p += 3;
    } else if (s == 0xFF) {
      p += 6, counted = false;
    } else if (s == 0x81) {
      if (p + 4 > size || calls.size() > 8) return w;
      calls.emplace_back(p + 4, b[p + 3]);
      p = base + u16(b + p + 1);
      continue;
    } else if (s == 0x82) {
      if (p + 2 > size) return w;
      loops.push_back(t);
      t += b[p + 1], p += 2;
    } else if (s == 0x83) {
      w.last = std::max(w.last, p + 1);
      break;
    } else if (s >= 0x88 && s <= 0x8B) {
      static const int extra[] = {0x200, 0x800, 0x1000, 0x2000};
      gateExtra += extra[s - 0x88], ++p, counted = false;
    } else if (s >= 0x8C && s <= 0x8F) {
      static const int extra[] = {0x100, 0x200, 0x800, 0x1000};
      t += extra[s - 0x8C], ++p, counted = false;
    } else {
      return w;
    }
    if (counted && !calls.empty() && --calls.back().second <= 0) {
      p = calls.back().first;
      calls.pop_back();
    }
  }
  w.end = std::max(t, lastOff);
  if (loops.size() >= 2 && loops[1] > loops[0]) w.loopFrom = loops[0], w.loopTo = loops[1];
  w.ok = w.notes > 0;
  return w;
}

// Steps to samples by the song's tempo changes.
int64_t samplesAt(const uint8_t* b, size_t song, int64_t steps) {
  const unsigned resolution = u16(b + song), changes = u16(b + song + 2);
  double seconds = 0;
  int64_t at = 0;
  for (unsigned i = 0; i < changes; ++i) {
    const uint8_t* c = b + song + 8 + 8 * i;
    const int64_t span = be32(c), micro = be32(c + 4);
    const bool lastOne = i + 1 == changes;
    const int64_t until = lastOne ? steps : std::min(steps, at + span);
    if (until > at && micro > 0) seconds += double(until - at) * double(micro) / 1e6 / resolution;
    if (lastOne || steps <= at + span) break;
    at += span;
  }
  return int64_t(seconds * SaturnPlayer::kRate);
}

// A sequence bank at `o`: its songs (0 when it is not one) and how far it reaches.
int seqBank(const uint8_t* b, size_t size, size_t o, size_t* reach = nullptr, bool walkAll = true) {
  if (o + 14 > size) return 0;
  const unsigned n = u16(b + o);
  if (n < 1 || n > 1024 || o + 2 + 4 * n > size || be32(b + o + 2) != 2 + 4 * n) return 0;
  size_t last = 0, far = o + 2 + 4 * n;
  int good = 0;
  for (unsigned i = 0; i < n; ++i) {
    const size_t so = be32(b + o + 2 + 4 * i);
    if (so < last || o + so + 8 > size) return 0;
    const uint8_t* h = b + o + so;
    const unsigned res = u16(h), changes = u16(h + 2), data = u16(h + 4), loop = u16(h + 6);
    if (!knownResolution(res) || changes < 1 || changes > 512 || data != 8 + 8 * changes || (loop && (loop < 8 || loop >= data)) || o + so + data >= size) return 0;
    last = so;
    if (walkAll || i == 0) {
      const Walk w = walk(b + o, size - o, so);
      if (w.ok) ++good, far = std::max(far, o + w.last);
      else if (i == 0) return 0;
    }
  }
  if (reach) *reach = far;
  return good ? int(n) : 0;
}

// A tone bank at `o`: its voices (0 when it is not one) and how far its samples reach.
int tonBank(const uint8_t* b, size_t size, size_t o, size_t* reach = nullptr) {
  if (o + 16 > size) return 0;
  const unsigned m = u16(b + o), v = u16(b + o + 2), p = u16(b + o + 4), l = u16(b + o + 6);
  if (m < 10 || (m & 1) || !(m <= v && v <= p && p <= l) || (v - m) % 18 || (p - v) % 10 || (l - p) % 10) return 0;
  const unsigned voices = (m - 8) / 2;
  if (voices > 128 || o + m > size) return 0;
  size_t next = u16(b + o + 8);
  if (next < l || (next - l) % 4) return 0;
  size_t far = 0;
  for (unsigned i = 0; i < voices; ++i) {
    const size_t at = u16(b + o + 8 + 2 * i);
    if (at != next || o + at + 4 > size) return 0;
    const unsigned layers = b[o + at + 2] + 1u;
    if (layers > 128) return 0;
    next = at + 4 + 32 * layers;
    if (o + next > size) return 0;
    for (unsigned k = 0; k < layers; ++k) {
      const uint8_t* L = b + o + at + 4 + 32 * k;
      const unsigned flags = u16(L + 2);
      const size_t start = size_t(flags & 0xF) << 16 | u16(L + 4), end = u16(L + 8);
      far = std::max(far, start + (end + 1) * (flags & 0x10 ? 1 : 2));
    }
  }
  if (far > 0x80000) return 0;
  if (reach) *reach = o + std::max(far, next);
  return int(voices);
}

bool isDriver(const uint8_t* b, size_t size) {
  static const uint8_t vectors[8] = {0, 0, 0xA0, 0, 0, 0, 0x10, 0};
  static const uint8_t table[16] = {0, 0, 4, 0x40, 0, 0, 7, 0, 0, 0, 5, 0, 0, 0, 6, 0};
  return size >= 0x1100 && !std::memcmp(b, vectors, 8) && !std::memcmp(b + 0x400, table, 16);
}

// The driver's file: by its name first, then any small file that looks like it.
std::string driverOf(Container& container) {
  {
    std::lock_guard lock(container.noteLock);
    if (auto found = container.notes.find("saturn driver"); found != container.notes.end()) return *std::static_pointer_cast<std::string>(found->second);
  }
  std::string found;
  // (Looking through the small files only on a Saturn disc.)
  bool saturn = false;
  if (auto image = container.image()) {
    uint8_t head[32];
    if (image->size() >= 32 && image->read(0, head, sizeof head)) saturn = !std::memcmp(head, "SEGA SEGASATURN", 15) || !std::memcmp(head + 16, "SEGA SEGASATURN", 15);
  }
  for (int pass = 0; pass < (saturn ? 2 : 1) && found.empty(); ++pass) {
    for (const Entry& e : container.files()) {
      const bool named = upper(baseOf(e.path)).rfind("SDDRV", 0) == 0;
      if (pass == 0 ? !named : (named || e.size < 0x3000 || e.size > 0x10000)) continue;
      auto source = container.open(e);
      uint8_t head[0x410];
      if (source && source->size() >= 0x1100 && source->read(0, head, sizeof head) && isDriver(head, 0x1100)) {
        found = e.path;
        break;
      }
    }
  }
  std::lock_guard lock(container.noteLock);
  container.notes["saturn driver"] = std::make_shared<std::string>(found);
  return found;
}

bool skipped(const Entry& e) {
  if (e.size < 0x20 || e.size > kLargest || e.path.rfind("CD-DA/", 0) == 0) return true;
  const std::string kind = kindOf(e.path);
  for (const char* k : {"CPK", "MPG", "AVI", "MOV", "STR", "ADX", "AIF", "AIFF", "WAV", "PCM", "TXT", "DUK"}) if (kind == k) return true;
  return false;
}

struct Bank {
  std::string file;
  size_t at = 0, reach = 0;
  int count = 0;
  bool tone = false;
};

uint64_t hashOf(const uint8_t* b, size_t n) {
  uint64_t h = 1469598103934665603ull;
  for (size_t i = 0; i < n; ++i) h = (h ^ b[i]) * 1099511628211ull;
  return h;
}

} // namespace

// --- Paths ---

std::string SaturnSong::path() const {
  char text[96];
  std::snprintf(text, sizeof text, "/@score~saturn~%d~%llx~%llx~%llx~", song, (unsigned long long)seqAt, (unsigned long long)tonAt, (unsigned long long)tonSize);
  return seqFile + text + tonFile + ".satseq";
}

bool saturnSongFrom(const std::string& path, SaturnSong& song) {
  const size_t mark = path.rfind("/@score~saturn~");
  if (mark == std::string::npos || path.size() < 7 || path.compare(path.size() - 7, 7, ".satseq")) return false;
  const std::string rest = path.substr(mark + 15, path.size() - 7 - mark - 15);
  unsigned long long seqAt = 0, tonAt = 0, tonSize = 0;
  int number = 0, used = 0;
  if (std::sscanf(rest.c_str(), "%d~%llx~%llx~%llx~%n", &number, &seqAt, &tonAt, &tonSize, &used) != 4 || used <= 0 || size_t(used) >= rest.size()) return false;
  song = SaturnSong();
  song.seqFile = path.substr(0, mark), song.song = number, song.seqAt = int64_t(seqAt);
  song.tonAt = int64_t(tonAt), song.tonSize = int64_t(tonSize), song.tonFile = rest.substr(size_t(used));
  return true;
}

bool saturnMeasure(Container& container, SaturnSong& song) {
  auto seq = fileBytes(container, song.seqFile);
  if (!seq || song.seqAt < 0 || size_t(song.seqAt) + 6 > seq->size()) return false;
  const uint8_t* b = seq->data() + song.seqAt;
  const size_t size = seq->size() - size_t(song.seqAt);
  if (song.song < 0 || unsigned(song.song) >= u16(b) || size_t(2 + 4 * song.song + 4) > size) return false;
  const size_t at = be32(b + 2 + 4 * song.song);
  // (The file may have changed since it was listed.)
  if (at + 8 > size || !knownResolution(u16(b + at)) || at + 8 + 8 * size_t(u16(b + at + 2)) > size) return false;
  const Walk w = walk(b, size, at);
  if (!w.ok) return false;
  if (w.loopFrom >= 0) {
    song.loopStart = samplesAt(b, at, w.loopFrom), song.loopEnd = samplesAt(b, at, w.loopTo);
    song.length = song.loopEnd;
  } else {
    song.loopStart = song.loopEnd = -1;
    song.length = samplesAt(b, at, w.end) + SaturnPlayer::kRate;  // (and the last notes dying away)
  }
  return song.length > 0;
}

// --- Finding the songs ---

std::vector<SaturnSong> saturnSongs(Container& container, const std::function<bool()>& stop) {
  {
    std::lock_guard lock(container.noteLock);
    if (auto found = container.notes.find("saturn songs"); found != container.notes.end()) return *std::static_pointer_cast<std::vector<SaturnSong>>(found->second);
  }
  std::vector<SaturnSong> songs;
  auto keep = [&] {
    std::lock_guard lock(container.noteLock);
    container.notes["saturn songs"] = std::make_shared<std::vector<SaturnSong>>(songs);
    return songs;
  };
  if (driverOf(container).empty()) return keep();
  std::vector<Bank> banks;
  for (const Entry& e : container.files()) {
    if (stop && stop()) return {};
    if (skipped(e)) continue;
    auto bytes = fileBytes(container, e.path);
    if (!bytes) continue;
    const uint8_t* b = bytes->data();
    const size_t size = bytes->size();
    bool any = false;
    for (size_t o = 0; o + 16 <= size; o += 2) {
      // (The first look is cheap: a sequence bank's first place is right after its table, a tone bank's are even.)
      const unsigned first = u16(b + o);
      if (first >= 1 && first <= 1024 && be32(b + o + 2) == 2 + 4 * first) {
        size_t reach = 0;
        if (const int n = seqBank(b, size, o, &reach)) {
          banks.push_back({e.path, o, reach, n, false}), any = true;
          o = (reach - 1) & ~size_t(1);
          continue;
        }
      }
      if (first >= 10 && !(first & 1) && first <= 264) {
        size_t reach = 0;
        if (const int n = tonBank(b, size, o, &reach); n >= (o ? 2 : 1)) {
          banks.push_back({e.path, o, std::min(reach, size), n, true}), any = true;
          // (Past its voices only: its samples are not looked through.)
          const size_t voices = o + u16(b + o + 8 + 2 * (n - 1));
          o = std::max(o, voices) & ~size_t(1);
          continue;
        }
      }
    }
    if (!any) forget(container, e.path);
  }
  if (getenv("SATDEBUG")) {
    std::fprintf(stderr, "saturn driver %s\n", driverOf(container).c_str());
    for (const Bank& k : banks) std::fprintf(stderr, "  %s %s @%zx..%zx: %d\n", k.tone ? "TON" : "SEQ", k.file.c_str(), k.at, k.reach, k.count);
  }
  // Each sequence bank with its tone bank: one of the same name, else the one before it in the same file (a sound
  // memory image keeps each bank's instruments just before its notes), else the one after, else the game's only one.
  std::vector<const Bank*> tones;
  for (const Bank& k : banks) if (k.tone) tones.push_back(&k);
  std::set<uint64_t> seen;
  for (const Bank& sb : banks) {
    if (sb.tone) continue;
    const Bank* tone = nullptr;
    if (sb.at == 0) {
      for (const Bank* t : tones) if (t->at == 0 && stemOf(t->file) == stemOf(sb.file) && t->file != sb.file) tone = t;
    }
    if (!tone) {
      for (const Bank* t : tones) if (t->file == sb.file && t->at < sb.at && (!tone || t->at > tone->at)) tone = t;
    }
    if (!tone) {
      for (const Bank* t : tones) if (t->file == sb.file && t->at > sb.at && (!tone || t->at < tone->at)) tone = t;
    }
    if (!tone && tones.size() == 1) tone = tones.front();
    if (!tone) continue;
    auto seq = fileBytes(container, sb.file);
    if (!seq) continue;
    const uint8_t* b = seq->data() + sb.at;
    const size_t size = sb.reach - sb.at;
    // (The same notes with the same instruments turn up in many files.)
    if (!seen.insert(hashOf(b, size) * 31 + hashOf(reinterpret_cast<const uint8_t*>(tone->file.data()), tone->file.size()) + tone->at).second) continue;
    // A tone bank ends where its samples do, or where the next bank begins.
    size_t tonEnd = tone->reach;
    for (const Bank& other : banks) if (other.file == tone->file && other.at > tone->at && other.at < tonEnd) tonEnd = other.at;
    for (int i = 0; i < sb.count; ++i) {
      SaturnSong song;
      song.seqFile = sb.file, song.seqAt = int64_t(sb.at), song.song = i, song.songs = sb.count;
      song.tonFile = tone->file, song.tonAt = int64_t(tone->at), song.tonSize = int64_t(tonEnd - tone->at);
      if (!saturnMeasure(container, song)) continue;
      song.title = stemOf(sb.file);
      if (sb.at) {
        char text[24];
        std::snprintf(text, sizeof text, " %llX", (unsigned long long)sb.at);
        song.title += text;
      }
      if (sb.count > 1) song.title += " " + std::to_string(i + 1);
      songs.push_back(std::move(song));
    }
  }
  return keep();
}

// --- The machine ---

namespace {

// Musashi is one CPU for the whole program: each machine brings its own state in and takes it out again.
std::mutex gCpu;
struct Machine;
Machine* gNow = nullptr;
bool gCpuReady = false;

struct Machine {
  void* chip = nullptr;
  uint8_t* ram = nullptr;
  std::vector<uint8_t> context;
  int irq = 0;
  bool irqChanged = false, running = false;
  int debt = 0;  // cycles run past the end of the last sample (zero or less)
  int64_t samples = 0;

  Machine() {
    chip = satscsp_create();
    ram = chip ? satscsp_ram(chip) : nullptr;
    if (chip) satscsp_set_irq(chip, &Machine::onIrq, this);
  }
  ~Machine() {
    if (chip) satscsp_destroy(chip);
  }
  Machine(const Machine&) = delete;
  Machine& operator=(const Machine&) = delete;

  // The chip changed its interrupt line, perhaps in the middle of an instruction: the CPU stops after it, and the line
  // is set before it goes on.
  static void onIrq(void* self, int level) {
    auto* m = static_cast<Machine*>(self);
    if (m->irq == level) return;
    m->irq = level, m->irqChanged = true;
    if (m->running) m68k_end_timeslice();
  }

  // The CPU starts from the vectors at 0 (stack, then where to begin).
  bool start() {
    if (!ram) return false;
    std::lock_guard lock(gCpu);
    if (!gCpuReady) m68k_init(), gCpuReady = true;
    gNow = this;
    m68k_set_cpu_type(M68K_CPU_TYPE_68000);
    m68k_pulse_reset();
    context.resize(m68k_context_size());
    m68k_get_context(context.data());
    gNow = nullptr;
    return true;
  }

  // Runs the CPU and the chip for `frames` samples. Null `out`: only time goes by.
  void run(int16_t* out, int frames) {
    std::lock_guard lock(gCpu);
    m68k_set_context(context.data());
    gNow = this;
    // One sample at a time: the chip's timers move on each sample, and the driver's timer stands still from the
    // moment it runs out until the driver starts it again, so any delay in answering slows the music down.
    INT32 left, right;
    for (int done = 0; done < frames; ++done) {
      for (int cycles = kCyclesPerSample + debt; cycles > 0;) {
        if (irqChanged) irqChanged = false, m68k_set_irq(unsigned(irq));
        running = true;
        const int ran = m68k_execute(cycles);
        running = false;
        if (ran <= 0) break;
        cycles -= ran;
        debt = cycles;  // (an instruction can run past the end: the next sample is that much shorter)
      }
      satscsp_render(chip, &left, &right, 1);
      ++samples;
      if (out) {
        out[done * 2] = int16_t(std::clamp<INT32>(left, -32768, 32767));
        out[done * 2 + 1] = int16_t(std::clamp<INT32>(right, -32768, 32767));
      }
    }
    m68k_get_context(context.data());
    gNow = nullptr;
  }

  unsigned read8(unsigned a) const {
    a &= 0xFFFFFF;
    if (a < 0x100000) return ram[a & (kMemory - 1)];
    if (a < 0x110000) return satscsp_r8(chip, a & 0xFFF);
    return 0;
  }
  unsigned read16(unsigned a) const {
    a &= 0xFFFFFE;
    if (a < 0x100000) return unsigned(ram[a & (kMemory - 1)]) << 8 | ram[(a + 1) & (kMemory - 1)];
    if (a < 0x110000) return satscsp_r16(chip, a & 0xFFF);
    return 0;
  }
  void write8(unsigned a, unsigned v) {
    a &= 0xFFFFFF;
    if (a < 0x100000) ram[a & (kMemory - 1)] = uint8_t(v);
    else if (a < 0x110000) satscsp_w8(chip, a & 0xFFF, uint8_t(v));
  }
  void write16(unsigned a, unsigned v) {
    a &= 0xFFFFFE;
    if (a < 0x100000) ram[a & (kMemory - 1)] = uint8_t(v >> 8), ram[(a + 1) & (kMemory - 1)] = uint8_t(v);
    else if (a < 0x110000) satscsp_w16(chip, a & 0xFFF, uint16_t(v));
  }
};

} // namespace

} // namespace gamemusic

// What the CPU sees (Musashi asks for it by these names).
extern "C" {
unsigned int m68k_read_memory_8(unsigned int a) { return gamemusic::gNow ? gamemusic::gNow->read8(a) : 0; }
unsigned int m68k_read_memory_16(unsigned int a) { return gamemusic::gNow ? gamemusic::gNow->read16(a) : 0; }
unsigned int m68k_read_memory_32(unsigned int a) { return gamemusic::gNow ? gamemusic::gNow->read16(a) << 16 | gamemusic::gNow->read16(a + 2) : 0; }
void m68k_write_memory_8(unsigned int a, unsigned int v) { if (gamemusic::gNow) gamemusic::gNow->write8(a, v); }
void m68k_write_memory_16(unsigned int a, unsigned int v) { if (gamemusic::gNow) gamemusic::gNow->write16(a, v); }
void m68k_write_memory_32(unsigned int a, unsigned int v) {
  if (gamemusic::gNow) gamemusic::gNow->write16(a, v >> 16), gamemusic::gNow->write16(a + 2, v & 0xFFFF);
}
unsigned int m68k_read_disassembler_16(unsigned int a) { return m68k_read_memory_16(a); }
unsigned int m68k_read_disassembler_32(unsigned int a) { return m68k_read_memory_32(a); }
}

namespace gamemusic {

struct SaturnPlayer::State {
  std::unique_ptr<Machine> machine;
  std::vector<uint8_t> memory;  // as it starts
  bool ok = false;
  int64_t stopAt = -1, fadeFrom = -1, fadeSamples = 0;  // -1: never

  bool begin() {
    machine = std::make_unique<Machine>();
    if (!machine->ram) return false;
    std::memcpy(machine->ram, memory.data(), std::min<size_t>(memory.size(), kMemory));
    return machine->start();
  }
};

SaturnPlayer::SaturnPlayer(std::vector<uint8_t> memory) : state_(std::make_unique<State>()) {
  if (memory.size() < 0x1100) return;
  state_->memory = std::move(memory);
  state_->ok = state_->begin();
}

SaturnPlayer::SaturnPlayer(Container& container, const SaturnSong& wanted, int loops, double fadeSeconds) : state_(std::make_unique<State>()) {
  SaturnSong song = wanted;
  if (!saturnMeasure(container, song)) return;
  const std::string driverFile = driverOf(container);
  auto driver = driverFile.empty() ? nullptr : fileBytes(container, driverFile);
  auto seq = fileBytes(container, song.seqFile), ton = fileBytes(container, song.tonFile);
  if (!driver || !seq || !ton || !isDriver(driver->data(), driver->size())) return;
  size_t seqEnd = 0;
  if (!seqBank(seq->data(), seq->size(), size_t(song.seqAt), &seqEnd)) return;
  if (song.tonAt < 0 || size_t(song.tonAt) >= ton->size()) return;
  // The notes first (small), then the instruments, as far as there is room.
  const size_t seqSize = seqEnd - size_t(song.seqAt);
  const size_t seqPlace = 0xB000, tonPlace = (seqPlace + seqSize + 0x1F) & ~size_t(0x1F);
  if (tonPlace >= size_t(kMemory)) return;
  const size_t tonSize = std::min({size_t(song.tonSize), ton->size() - size_t(song.tonAt), size_t(kMemory) - tonPlace});
  std::vector<uint8_t>& m = state_->memory;
  m.assign(kMemory, 0);
  std::memcpy(m.data(), driver->data(), std::min<size_t>(driver->size(), 0xA000));
  std::memcpy(&m[seqPlace], seq->data() + song.seqAt, seqSize);
  std::memcpy(&m[tonPlace], ton->data() + song.tonAt, tonSize);
  auto area = [&](size_t at, int kind, size_t place, size_t size) {
    m[at] = uint8_t(kind << 4);
    m[at + 1] = uint8_t(place >> 16), m[at + 2] = uint8_t(place >> 8), m[at + 3] = uint8_t(place);
    m[at + 4] = 0x80;
    m[at + 5] = uint8_t(size >> 16), m[at + 6] = uint8_t(size >> 8), m[at + 7] = uint8_t(size);
  };
  area(0x500, 0, tonPlace, tonSize);
  area(0x508, 1, seqPlace, seqSize);
  m[0x510] = 0xFF;
  std::memset(&m[0x700], 0, 0x80);
  const uint8_t mixer[] = {0x87, 0, 0, 0}, volume[] = {0x05, 0, 0, 0x7F}, start[] = {0x01, 0, 0, uint8_t(song.song)};
  std::memcpy(&m[0x700], mixer, 4), std::memcpy(&m[0x720], volume, 4), std::memcpy(&m[0x740], start, 4);
  if (song.loopEnd > song.loopStart && song.loopStart >= 0) {
    if (loops < 100000) {
      state_->fadeFrom = song.loopStart + int64_t(std::max(1, loops)) * (song.loopEnd - song.loopStart);
      state_->fadeSamples = int64_t(fadeSeconds * kRate);
      state_->stopAt = state_->fadeFrom + state_->fadeSamples;
    }
  } else {
    state_->stopAt = song.length;
  }
  state_->ok = state_->begin();
}

SaturnPlayer::~SaturnPlayer() = default;

bool SaturnPlayer::ok() const { return state_->ok; }

int SaturnPlayer::render(int16_t* stereo, int frames) {
  State& s = *state_;
  if (!s.ok || frames <= 0) return 0;
  const int64_t at = s.machine->samples;
  if (s.stopAt >= 0) frames = int(std::min<int64_t>(frames, s.stopAt - at));
  if (frames <= 0) return 0;
  s.machine->run(stereo, frames);
  if (s.fadeFrom >= 0 && s.fadeSamples > 0 && at + frames > s.fadeFrom) {
    for (int i = 0; i < frames; ++i) {
      const int64_t into = at + i - s.fadeFrom;
      if (into <= 0) continue;
      const double gain = std::max(0.0, 1.0 - double(into) / double(s.fadeSamples));
      stereo[i * 2] = int16_t(stereo[i * 2] * gain), stereo[i * 2 + 1] = int16_t(stereo[i * 2 + 1] * gain);
    }
  }
  return frames;
}

void SaturnPlayer::seek(int64_t sample) {
  State& s = *state_;
  if (!s.ok) return;
  if (sample < s.machine->samples && !s.begin()) {
    s.ok = false;
    return;
  }
  while (s.machine->samples < sample) s.machine->run(nullptr, int(std::min<int64_t>(4096, sample - s.machine->samples)));
}

int64_t SaturnPlayer::position() const { return state_->ok ? state_->machine->samples : 0; }

} // namespace gamemusic
