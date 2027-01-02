// Sega's discs keep much of their music as sound without a header; this finds it. First the Dreamcast, the Saturn below.
//
// Dreamcast games' streams without a header: 4-bit ADPCM for the console's own sound chip (Yamaha's AICA), or 16-bit
// samples, written to the disc as they are. Nothing says what they are; the sound itself does (27 Dec 2026):
//   - Every nibble makes the ADPCM's step grow or shrink. Over a real sound that comes to nothing (Marvel vs. Capcom
//     0.0002, Test Drive 6 0.0005); any other data makes it grow without end (0.25). And there are as many nibbles down
//     as up.
//   - Two channels taking turns, in blocks of the right size, sound alike (Tomb Raider: 0.99; wrong sizes under 0.5).
//   - The speed is nowhere: 44,100 unless the top of the band is as loud as the rest, which is 22,050 (Test Drive 6).
#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <set>

#include "readers.h"

namespace gamemusic {

namespace {

constexpr int kSteps[8] = {230, 230, 230, 230, 307, 409, 512, 614};

std::vector<float> aica(const std::vector<uint8_t>& b, int side = -1) {
  // (`side`: 0 or 1, when each byte holds a sample of both channels.)
  std::vector<float> out;
  out.reserve(b.size() * (side < 0 ? 2 : 1));
  int now = 0, step = 127;
  auto one = [&](int n) {
    const int delta = step * ((n & 7) * 2 + 1) / 8;
    now = std::clamp(n & 8 ? now - delta : now + delta, -32768, 32767);
    step = std::clamp(step * kSteps[n & 7] >> 8, 127, 24576);
    out.push_back(float(now));
  };
  for (const uint8_t v : b) {
    if (side != 1) one(v & 15);
    if (side != 0) one(v >> 4);
  }
  return out;
}

double alikeIn(const std::vector<float>& a, const std::vector<float>& b, size_t from, size_t n) {
  double ma = 0, mb = 0, aa = 0, bb = 0, ab = 0;
  for (size_t i = from; i < n; ++i) ma += a[i], mb += b[i];
  ma /= double(n - from), mb /= double(n - from);
  for (size_t i = from; i < n; ++i) aa += (a[i] - ma) * (a[i] - ma), bb += (b[i] - mb) * (b[i] - mb), ab += (a[i] - ma) * (b[i] - mb);
  // (Near silence says nothing.)
  if (aa / double(n - from) < 100 * 100 || bb / double(n - from) < 100 * 100) return 0;
  return ab / std::sqrt(aa * bb);
}

// Fifth of a second by fifth: a loud song's encoder and decoder part ways now and then, and the whole sound moves to one
// side for a while (Marvel vs. Capcom).
double alike(const std::vector<float>& a, const std::vector<float>& b, size_t from = 0) {
  constexpr size_t kPart = 8192;
  const size_t n = std::min(a.size(), b.size());
  double sum = 0;
  int parts = 0;
  for (size_t at = from; at + kPart <= n; at += kPart) sum += alikeIn(a, b, at, at + kPart), ++parts;
  return parts ? sum / parts : n > from + 256 ? alikeIn(a, b, from, n) : 0;
}

void fft(std::vector<std::complex<double>>& x) {
  const size_t n = x.size();
  for (size_t i = 1, j = 0; i < n; ++i) {
    size_t bit = n >> 1;
    for (; j & bit; bit >>= 1) j ^= bit;
    j ^= bit;
    if (i < j) std::swap(x[i], x[j]);
  }
  for (size_t len = 2; len <= n; len <<= 1) {
    const std::complex<double> turn = std::polar(1.0, -2 * 3.14159265358979323846 / double(len));
    for (size_t i = 0; i < n; i += len) {
      std::complex<double> w = 1;
      for (size_t k = 0; k < len / 2; ++k, w *= turn) {
        const auto u = x[i + k], v = x[i + k + len / 2] * w;
        x[i + k] = u + v, x[i + k + len / 2] = u - v;
      }
    }
  }
}

// How loud the sound is in 64 parts of its band.
std::array<double, 64> band(const std::vector<float>& s) {
  constexpr size_t kSize = 1024;
  std::array<double, 64> power{};
  std::vector<std::complex<double>> x(kSize);
  for (size_t at = 0; at + kSize <= s.size(); at += kSize) {
    double mean = 0;
    for (size_t i = 0; i < kSize; ++i) mean += s[at + i];
    mean /= double(kSize);
    for (size_t i = 0; i < kSize; ++i) x[i] = (s[at + i] - mean) * (0.5 - 0.5 * std::cos(2 * 3.14159265358979323846 * double(i) / double(kSize)));
    fft(x);
    for (size_t i = 0; i < kSize / 2; ++i) power[i / 8] += std::norm(x[i]);
  }
  return power;
}

// A sound keeps to its middle: averaged over a twentieth of a second hardly anything is left of it. A stream put together
// wrongly goes on from another place with every block, and its middle wanders. (The part of the sound that such averages
// make up; the beginning, where the decoder has yet to find its step, does not count.)
double wanders(const std::vector<float>& s) {
  constexpr size_t kPart = 2048, kSkip = 4096;
  double all = 0, slow = 0, mean = 0;
  std::vector<double> parts;
  for (size_t at = kSkip; at + kPart <= s.size(); at += kPart) {
    double sum = 0;
    for (size_t i = 0; i < kPart; ++i) sum += s[at + i];
    sum /= double(kPart);
    for (size_t i = 0; i < kPart; ++i) all += (s[at + i] - sum) * (s[at + i] - sum);
    parts.push_back(sum), mean += sum;
  }
  if (parts.size() < 4) return 1;
  mean /= double(parts.size());
  for (const double p : parts) slow += (p - mean) * (p - mean);
  return (slow + 1) / (all / double(kPart) + 1);
}

// The highest eighth of the band against the lowest, in dB.
double top(const std::vector<float>& s) {
  const auto p = band(s);
  double low = 1, high = 1;
  for (size_t i = 0; i < 8; ++i) low += p[i], high += p[56 + i];
  return 10 * std::log10(high / low);
}

// The signs of the speed (measured on 56 discs' CD tracks, 27 Dec 2026): where the bass begins, as if the sound ran at
// 44,100 (the frequency below which a fiftieth of its power lies: about 48 Hz on a CD, twice that when it really runs at
// 22,050), and how far the band falls at its very edge (a recording at 44,100 falls there, one cut down to 22,050 hardly).
struct Tone {
  double bass = 0, edge = 0, top = -99;
};
Tone toneOf(const std::vector<float>& s) {
  constexpr size_t kSize = 8192, kHalf = kSize / 2;
  std::vector<double> power(kHalf);
  std::vector<std::complex<double>> x(kSize);
  for (size_t at = 0; at + kSize <= s.size(); at += kSize) {
    double mean = 0;
    for (size_t i = 0; i < kSize; ++i) mean += s[at + i];
    mean /= double(kSize);
    for (size_t i = 0; i < kSize; ++i) x[i] = (s[at + i] - mean) * (0.5 - 0.5 * std::cos(2 * 3.14159265358979323846 * double(i) / double(kSize)));
    fft(x);
    for (size_t i = 3; i < kHalf; ++i) power[i] += std::norm(x[i]);
  }
  auto level = [&](double a, double b) {
    double sum = 1e-9;
    const size_t from = size_t(a * double(kHalf)), to = size_t(b * double(kHalf));
    for (size_t i = from; i < to; ++i) sum += power[i];
    return 10 * std::log10(sum / double(to - from));
  };
  Tone t;
  double all = 0, sum = 0;
  for (const double p : power) all += p;
  if (all <= 0) return t;
  size_t i = 0;
  while (i < kHalf && (sum += power[i]) < all * 0.02) ++i;
  t.bass = double(i) / double(kSize) * 44100;
  t.top = level(0.875, 0.999) - level(0.004, 0.125), t.edge = level(0.80, 0.88) - level(0.97, 0.998);
  return t;
}

// The middle one of several songs' signs, each by itself.
Tone middleOf(const std::vector<Tone>& tones) {
  auto of = [&](double Tone::*which) {
    std::vector<double> v;
    for (const Tone& x : tones) v.push_back(x.*which);
    std::sort(v.begin(), v.end());
    return v[v.size() / 2];
  };
  return tones.empty() ? Tone{} : Tone{of(&Tone::bass), of(&Tone::edge), of(&Tone::top)};
}

bool isAdpcm(Source& file, int64_t from, int64_t size) {
  std::vector<uint8_t> b(0x4000);
  int sung = 0;
  for (const double part : {0.08, 0.3, 0.5, 0.7, 0.88}) {
    const int64_t at = from + int64_t(double(size) * part) / 0x100 * 0x100;
    if (at + int64_t(b.size()) > from + size || !file.read(at, b.data(), b.size())) return false;
    double grows = 0;
    int counts[16] = {};
    for (const uint8_t v : b) ++counts[v & 15], ++counts[v >> 4];
    const double all = double(b.size() * 2);
    int down = 0;
    double uneven = 0;
    for (int n = 0; n < 8; ++n) grows += std::log(kSteps[n] / 256.0) * (counts[n] + counts[n + 8]) / all, down += counts[n + 8], uneven += std::abs(counts[n] - counts[n + 8]) / all;
    if (grows > 0.004) return false;
    // (Nothing but quiet: neither for nor against. Zeros at the end of a file are the same.)
    if (grows < -0.09) continue;
    if (std::fabs(down / all - 0.5) > 0.06 || uneven > 0.15) return false;
    ++sung;
  }
  return sung >= 2;
}

struct Shape {
  int channels = 1, block = 0;
};

constexpr int kBlocks[] = {0x100, 0x200, 0x400, 0x800, 0x1000, 0x2000, 0x4000, 0x8000, 0x10000};
constexpr size_t kBlockCount = std::size(kBlocks);

// How alike the two sides are and how far they wander for each way of taking turns (then: a nibble each; the last: one
// channel): gathered over a few files of a game, which all have one shape.
struct Signs {
  std::array<double, kBlockCount + 1> same{};
  std::array<double, kBlockCount + 2> drift{};
  int places = 0;

  void add(Source& file, int64_t from, int64_t size) {
    constexpr size_t kTake = 0x20000;
    std::vector<uint8_t> b(0x40000);
    bool first = false;
    for (const double part : {0.25, 0.6}) {
      const int64_t at = int64_t(double(size) * part) / 0x20000 * 0x20000;
      const int64_t have = std::min<int64_t>(int64_t(b.size()), size - at);
      if (have < 0x8000 || (first && at == 0) || !file.read(from + at, b.data(), size_t(have))) continue;
      first = first || at == 0;
      ++places;
      for (size_t k = 0; k < kBlockCount; ++k) {
        const size_t block = size_t(kBlocks[k]);
        std::vector<uint8_t> left, right;
        for (size_t p = 0; p + 2 * block <= size_t(have) && left.size() < kTake; p += 2 * block) {
          left.insert(left.end(), b.begin() + int64_t(p), b.begin() + int64_t(p + block)), right.insert(right.end(), b.begin() + int64_t(p + block), b.begin() + int64_t(p + 2 * block));
        }
        const auto one = aica(left), other = aica(right);
        same[k] += alike(one, other, 4096), drift[k] += std::log(wanders(one)) / 2 + std::log(wanders(other)) / 2;
      }
      b.resize(size_t(have));
      const auto left = aica(b, 0), right = aica(b, 1);
      same[kBlockCount] += alike(left, right, 4096), drift[kBlockCount] += std::log(wanders(left)) / 2 + std::log(wanders(right)) / 2;
      drift[kBlockCount + 1] += std::log(wanders(aica(b)));
      b.resize(0x40000);
    }
  }

  Shape shape() const {
    if (!places) return {};
    const size_t best = size_t(std::max_element(same.begin(), same.end()) - same.begin());
    const double most = same[best] / places;
    double second = 0;
    for (size_t k = 0; k < same.size(); ++k) if (k != best) second = std::max(second, same[k] / places);
    if (most >= 0.15 && most > second * 2.5) return best == kBlockCount ? Shape{2, 0} : Shape{2, kBlocks[best]};
    // (Sides with little in common: the way that wanders least.)
    const size_t calm = size_t(std::min_element(drift.begin(), drift.end()) - drift.begin());
    if (calm > kBlockCount || drift[calm] > -1.5 * places || drift[calm] > drift[kBlockCount + 1] - 1 * places) return {};
    return calm == kBlockCount ? Shape{2, 0} : Shape{2, kBlocks[calm]};
  }
};

// One channel's sound from the middle of the file, to hear its speed.
std::vector<float> oneSide(Source& file, int64_t from, int64_t size, const Shape& s, int64_t each = 0x8000) {
  std::vector<uint8_t> all;
  for (const double part : {0.3, 0.6}) {
    std::vector<uint8_t> b(size_t(std::min(each, size / 8)));
    const int64_t turn = s.block ? int64_t(s.block) * 2 : 1, at = int64_t(double(size) * part) / 0x20000 * 0x20000;
    for (int64_t p = at, got = 0; got < int64_t(b.size());) {
      const int64_t take = s.block ? std::min<int64_t>(s.block, int64_t(b.size()) - got) : int64_t(b.size());
      if (p + take > size || !file.read(from + p, b.data() + got, size_t(take))) break;
      got += take, p += s.block ? turn : take;
    }
    all.insert(all.end(), b.begin(), b.end());
  }
  return aica(all, s.channels == 2 && !s.block ? 0 : -1);
}

// Zeros at the end are no sound (they would push the ADPCM to one side).
int64_t trimmed(Source& file, int64_t from, int64_t size) {
  std::vector<uint8_t> b(0x10000);
  while (size > 0) {
    const int64_t take = std::min<int64_t>(size, int64_t(b.size()));
    if (!file.read(from + size - take, b.data(), size_t(take))) return size;
    for (int64_t i = take; i-- > 0;) if (b[size_t(i)]) return size - take + i + 1;
    size -= take;
  }
  return 0;
}

} // namespace

bool isDreamcast(Container& container) {
  std::lock_guard lock(container.noteLock);
  auto& note = container.notes["is dreamcast"];
  if (!note) {
    bool katana = false;
    if (const auto image = container.image()) {
      uint8_t head[32] = {};
      if (image->read(0, head, sizeof head)) katana = !std::memcmp(head, "SEGA SEGAKATANA", 15) || !std::memcmp(head + 16, "SEGA SEGAKATANA", 15);
    }
    note = std::make_shared<bool>(katana || container.find("1ST_READ.BIN"));
  }
  return *std::static_pointer_cast<bool>(note);
}

std::string rightSide(const std::string& path) {
  const size_t dot = path.rfind('.');
  if (dot == std::string::npos || dot < 2) return {};
  std::string other = path;
  // (Crash Nitro Kart: "barin1.l" and "barin1.r".)
  if (path.size() == dot + 2 && (path.back() == 'l' || path.back() == 'L')) return other.back() = path.back() == 'l' ? 'r' : 'R', other;
  // (Rogue Ops: "x.adpcml" and "x.adpcmr".)
  if (path.size() == dot + 7 && lowerCase(path.substr(dot)) == ".adpcml") return other.back() = path.back() == 'l' ? 'r' : 'R', other;
  if (path[dot - 1] == 'L') other[dot - 1] = 'R';
  else if (path[dot - 1] == 'l') other[dot - 1] = 'r';
  else return {};
  return other;
}

namespace {

// Rayman 2's .DCZ: a list of WAV files, each at a sector of its own (0x2C bytes an entry: sector, size, 2 bytes, name).
// A level's music is cut into numbered pieces of a few bars, SK01, SK02 ...: those of one name are one song.
bool rayman(Container& disc, const Entry& entry, std::vector<Track>& tracks) {
  const auto file = disc.open(entry);
  uint8_t h[16];
  if (!file || !file->read(0, h, sizeof h)) return false;
  const uint32_t count = le32(h + 8);
  if (count < 1 || count > 2000 || le32(h) != 16 + count * 0x2C) return false;
  std::vector<uint8_t> list(size_t(count) * 0x2C);
  if (!file->read(16, list.data(), list.size())) return false;
  std::map<std::string, std::vector<std::pair<std::string, RawSound>>> songs;
  for (uint32_t i = 0; i < count; ++i) {
    const uint8_t* e = &list[size_t(i) * 0x2C];
    const int64_t at = int64_t(le32(e)) * 0x800;
    std::string name(reinterpret_cast<const char*>(e) + 10, strnlen(reinterpret_cast<const char*>(e) + 10, 30));
    uint8_t w[0x40];
    if (!file->read(at, w, sizeof w) || std::memcmp(w, "RIFF", 4) || std::memcmp(w + 12, "fmt ", 4)) continue;
    const size_t data = 20 + le32(w + 16);
    if (data > 0x30 || std::memcmp(w + data, "data", 4)) continue;
    RawSound s;
    s.offset = at + int64_t(data) + 8, s.size = std::min<int64_t>(le32(w + data + 4), file->size() - s.offset);
    s.channels = w[22], s.rate = int(le32(w + 24));
    const int format = w[20] | w[21] << 8, bits = w[34] | w[35] << 8;
    if (format == 1 && bits == 16) s.codec = 's', s.block = s.channels > 1 ? 2 : 0;
    else if (format == 0 && bits == 4) s.codec = 'a', s.block = 0;
    else continue;
    if (s.size < 0x1000 || s.channels < 1 || s.channels > 2) continue;
    if (const size_t dot = name.rfind('.'); dot != std::string::npos) name.resize(dot);
    std::string stem = name.substr(0, name.find_first_of("0123456789"));
    if (stem.empty() || s.codec == 'a') stem = name;
    songs[stem].emplace_back(name, s);
  }
  for (auto& [stem, pieces] : songs) {
    std::sort(pieces.begin(), pieces.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    std::vector<RawSound> same;
    for (const auto& p : pieces) if (p.second.rate == pieces[0].second.rate && p.second.channels == pieces[0].second.channels && p.second.codec == pieces[0].second.codec) same.push_back(p.second);
    tracks.push_back(same.size() > 1 && same.size() <= 200 ? joinedTrack(entry.path, same, stem) : rawTrack(entry.path, same[0], stem));
  }
  return !songs.empty();
}

} // namespace

// Disney's Dinosaur cuts its songs into files that follow on to the sample, 5LAC1AA.RAW, 5LAC1AB.RAW and so on: the whole
// song's files, from the first. Empty: not one of them.
std::vector<const Entry*> letteredParts(Container& disc, const std::string& path) {
  std::vector<const Entry*> parts;
  const size_t dot = path.rfind('.');
  if (dot == std::string::npos || dot < 3 || (path[dot - 2] | 32) != 'a' || !std::isalpha(uint8_t(path[dot - 1]))) return parts;
  std::string name = path;
  auto part = [&](char letter) { name[dot - 1] = letter; return disc.find(name); };
  const char first = std::isupper(uint8_t(path[dot - 1])) ? 'A' : 'a';
  char from = path[dot - 1];
  while (from > first && part(char(from - 1))) --from;
  for (char c = from; c <= first + 25; ++c) {
    const Entry* e = part(c);
    if (!e) break;
    parts.push_back(e);
  }
  return parts;
}

// Its recordings have no header; how fast they go is said by one of them, three seconds of silence.
bool dinosaur(Container& disc, const Entry& entry, std::vector<Track>& tracks) {
  const size_t slash = entry.path.rfind('/');
  if (slash == std::string::npos) return false;
  const std::string folder = entry.path.substr(0, slash + 1);
  const Entry* silence = disc.find(folder + "SILENCE3SEC.RAW");
  if (!silence || silence->size != 3 * 22050 * 4) return false;
  if (entry.path.compare(slash + 1, 7, "SILENCE") == 0 || entry.path.compare(slash + 1, 4, "TEST") == 0) return true;
  RawSound sound;
  sound.codec = 's', sound.rate = 22050, sound.channels = 2, sound.block = 2, sound.size = entry.size / 4 * 4;
  std::string title = titled(entry.path);
  if (const auto parts = letteredParts(disc, entry.path); parts.size() > 1) {
    if (parts[0]->path != entry.path) return true;  // (listed with the first)
    sound.codec = 'j', sound.count = 0;
    for (const Entry* e : parts) sound.count += e->size / 4;
    title = titled(entry.path.substr(0, entry.path.rfind('.') - 2));
  }
  Track track = rawTrack(entry.path, sound, title);
  const bool song = folder.find("MUSIQUES") != std::string::npos;
  track.about = song && sound.samples() >= 10 * 22050 ? "music" : song ? "" : "sfx/ambience";
  tracks.push_back(std::move(track));
  return true;
}

// Street Fighter Alpha 3 has its songs as plain samples, 4 KB of each side in turn: P0000.BIN to P0330.BIN. Of some there is
// a copy a quarter the size beside it (.DVI), which is how the disc is told.
bool alpha3(Container& disc, const Entry& entry, std::vector<Track>& tracks) {
  const std::string& p = entry.path;
  if (p.size() != 9 || p[0] != 'P' || p.find_first_not_of("0123456789ABCDEF", 1) != 5 || entry.size % 0x2000) return false;
  const Entry *first = disc.find("P0000.BIN"), *copy = disc.find("P0000.DVI");
  if (!first || !copy || first->size != copy->size * 4) return false;
  const auto file = disc.open(entry);
  if (!file) return false;
  RawSound sound;
  sound.codec = 's', sound.rate = 22050, sound.channels = 2, sound.block = 0x1000;
  sound.size = (trimmed(*file, 0, entry.size) + 0x1FFF) & ~int64_t(0x1FFF);
  // (A stage's song goes on to the last sample: it starts again. One that ends has silence behind it.)
  if (sound.size == entry.size && sound.samples() >= 20 * sound.rate) sound.loopStart = 0, sound.loopEnd = sound.samples();
  Track track = rawTrack(p, sound, titled(p));
  if (sound.samples() >= 10 * sound.rate) track.about = "music";
  tracks.push_back(std::move(track));
  return true;
}

// Ready 2 Rumble Boxing: Round 2 has everything in one archive: "RAT", how many, and for each its name, its kind (8 letters
// each), size, two dates and place. Kinds beginning with SDFX are 16-bit samples at 22,050 (DWAV the same as ADPCM).
bool rumble(Container& disc, const Entry& entry, std::vector<Track>& tracks) {
  const auto file = disc.open(entry);
  uint8_t h[16];
  if (!file || !file->read(0, h, sizeof h) || std::memcmp(h, "RAT", 4)) return false;
  auto le = [](const uint8_t* p) { return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24; };
  const uint32_t count = le(h + 8);
  std::vector<uint8_t> list(size_t(count < 0x10000 ? count : 0) * 32);
  if (list.empty() || !file->read(0x20, list.data(), list.size())) return false;
  std::set<uint32_t> sizes;  // (some lie there under two names)
  for (size_t i = 0; i < list.size(); i += 32) {
    const uint8_t* e = &list[i];
    const uint32_t size = le(e + 16), at = le(e + 28);
    if (std::memcmp(e + 8, "SDFX", 4) || size < 5 * 22050 * 2 || int64_t(at) + size > entry.size || !sizes.insert(size).second) continue;
    RawSound sound;
    sound.codec = 's', sound.rate = 22050, sound.channels = 1, sound.offset = at, sound.size = size & ~1u;
    std::string name;
    for (int k = 0; k < 8 && e[k]; ++k) name += e[k] == '_' ? ' ' : char(e[k]);
    if (name.compare(0, 2, "D ") == 0) name.erase(0, 2);
    Track track = rawTrack(entry.path, sound, name);
    const bool scene = name.compare(0, 3, "SU ") == 0 && name.back() == 'M' && size >= 20 * 22050 * 2;
    if (scene || name.find("MUS") != std::string::npos || name.find("TUNE") != std::string::npos || name.find("AEROB") != std::string::npos) track.about = "music";
    else if (name.find("MBI") != std::string::npos || name.find("CRWD") != std::string::npos) track.about = "sfx/voice";
    tracks.push_back(std::move(track));
  }
  return true;
}

static bool dreamcastSound(Container& disc, const Entry& entry, std::vector<Track>& tracks, bool all_) {
  if (entry.size < 0x6000 || madeUp(entry.path) != std::string::npos || !isDreamcast(disc)) return false;
  const std::string kind = extensionOf(entry.path);
  if (kind == "dcz") return rayman(disc, entry, tracks);
  if (kind == "raw" && dinosaur(disc, entry, tracks)) return true;
  if (kind == "bin" && alpha3(disc, entry, tracks)) return true;
  if (kind == "rat") return rumble(disc, entry, tracks);
  for (const char* no : {"dvi", "sfd", "adx", "afs", "wav", "pvr", "exe", "dll", "ttf", "bmp", "jpg", "mpg", "avi", "cpk", "ahx", "track", "wmv", "mlt", "mlk", "msb", "mpb", "osb", "kat", "sml"}) if (kind == no) return false;
  const auto file = disc.open(entry);
  if (!file) return false;
  uint8_t h[0x40];
  if (!file->read(0, h, sizeof h)) return false;
  if (kind == "arc" && !std::memcmp(h, "RIFF", 4)) return false;  // (wave files one behind the other, with a list beside them: they are songs of their own)
  auto le = [&](size_t at) { return uint32_t(h[at]) | uint32_t(h[at + 1]) << 8 | uint32_t(h[at + 2]) << 16 | uint32_t(h[at + 3]) << 24; };
  // Quantic Dream's songs (Omikron) have a player of their own.
  if (kind == "adp" && int64_t(le(0) & 0xFFFFFF) + 16 == entry.size && !le(4) && !le(8) && !le(12)) return false;
  // A bank that says everything (Yoshia no Oka's and Miss Moonlight's .ASD): 1, 16 bits, channels, rate, then where each begins, with a head of its own.
  if (kind == "asd" && h[0] == 1 && h[1] == 16 && (h[2] == 1 || h[2] == 2) && !h[3] && le(4) >= 4000 && le(4) <= 48000) {
    uint32_t first = 0xFFFFFFFFu;
    for (size_t at = 16; at < sizeof h && first == 0xFFFFFFFFu; at += 4) first = le(at);
    if (first < 0x20 || first > 0x10000 || first % 4) return false;
    std::vector<uint8_t> t(first - 16);
    if (!file->read(16, t.data(), t.size())) return false;
    std::set<uint32_t> seen;
    int number = 0;
    for (size_t at = 0; at + 4 <= t.size(); at += 4) {
      const uint32_t v = uint32_t(t[at]) | uint32_t(t[at + 1]) << 8 | uint32_t(t[at + 2]) << 16 | uint32_t(t[at + 3]) << 24;
      uint8_t s[32];
      if (v == 0xFFFFFFFFu || v < first || int64_t(v) + 32 > entry.size || !seen.insert(v).second || !file->read(v, s, sizeof s)) continue;
      auto of = [&](size_t k) { return uint32_t(s[k]) | uint32_t(s[k + 1]) << 8 | uint32_t(s[k + 2]) << 16 | uint32_t(s[k + 3]) << 24; };
      // (Its own size, twice, and then what a WAV file says of its samples.)
      if (of(0) != of(4) || int64_t(v) + 32 + of(0) > entry.size + 32 || s[8] != 1 || s[9] || s[10] < 1 || s[10] > 2 || of(12) < 4000 || of(12) > 48000 || s[22] != 16) continue;
      RawSound song;
      song.codec = 's', song.rate = int(of(12)), song.channels = s[10], song.block = s[10] == 2 ? 2 : 0;
      song.offset = int64_t(v) + 32, song.size = std::min<int64_t>(of(0), entry.size - song.offset) & ~int64_t(3);
      ++number;
      if (song.size >= int64_t(song.rate) * song.channels) tracks.push_back(rawTrack(entry.path, song, titled(entry.path) + " " + std::to_string(number)));
    }
    return true;
  }
  // (Files of no kind of their own hold a character's voices or anything at all; streams have an ending that says so.)
  // (`all_`: a disc that gave nothing is looked through once more, those as well.)
  const bool anything = !all_ && (kind.empty() || kind == "bin" || kind == "dat");
  RawSound sound;
  // A side's file with the other side beside it (Soulcalibur's GBGM01L.P16 and GBGM01R.P16): one song, listed for the left.
  auto twinOf = [&]() -> const Entry* {
    const std::string other = rightSide(entry.path);
    const Entry* twin = other.empty() ? nullptr : disc.find(other);
    return twin && twin->size == entry.size ? twin : nullptr;
  };
  auto isRight = [&] {
    std::string other = entry.path;
    const size_t dot = other.rfind('.');
    if (dot == std::string::npos || dot < 2 || (other[dot - 1] != 'R' && other[dot - 1] != 'r')) return false;
    other[dot - 1] = other[dot - 1] == 'R' ? 'L' : 'l';
    const Entry* twin = disc.find(other);
    return twin && twin->size == entry.size;
  };
  if (kind == "p16") {
    if (isRight()) return true;
    const bool pair = twinOf() != nullptr;
    std::vector<uint8_t> b(0x20000);
    std::vector<float> all, odd, even, next;
    const int64_t at = std::min<int64_t>(entry.size / 2, std::max<int64_t>(0, entry.size - int64_t(b.size()))) & ~int64_t(3);
    const size_t have = size_t(std::min<int64_t>(int64_t(b.size()), entry.size - at)) & ~size_t(3);
    if (!file->read(at, b.data(), have)) return false;
    for (size_t i = 0; i + 1 < have; i += 2) all.push_back(float(int16_t(b[i] | b[i + 1] << 8)));
    if (all.size() < 1000) return false;
    const std::vector<float> one(all.begin() + 1, all.end()), two(all.begin() + 2, all.end());
    const double near = alike(all, one), far = alike(all, two);
    if (std::max(near, far) < 0.5) return false;
    // (Neighbours far more alike than every other one: one channel.)
    const bool mono = pair || 1 - near < 0.45 * (1 - far);
    sound.codec = pair ? 't' : 's', sound.channels = pair || !mono ? 2 : 1, sound.block = mono ? 0 : 2;
    sound.size = entry.size / 4 * 4, sound.guessed = true;
    Track t = rawTrack(entry.path, sound, titled(entry.path, pair));
    tracks.push_back(std::move(t));
    return true;
  }
  int64_t from = 0;
  Shape shape;
  bool told = false;
  if (le(0) == 1 && le(4) >= 8000 && le(4) <= 48000 && le(8) == 4 && le(0x18) >= 1 && le(0x18) <= 2 && le(0xC) >= 0x100 && le(0xC) <= 0x10000 && entry.size > 0x2000) {
    // (Test Drive Le Mans says it: speed, bits, block, how many, samples, channels. As .str such files are vgmstream's own.)
    if (kind == "str") return false;
    told = true, from = 0x800, sound.rate = int(le(4)), shape.channels = int(le(0x18)), shape.block = shape.channels > 1 ? int(le(0xC)) : 0;
  }
  int64_t size = entry.size - from;
  if ((!told && anything) || !isAdpcm(*file, from, size)) return false;
  if (isRight()) return true;
  size = trimmed(*file, from, size);
  if (size < 0x2000) return false;
  const bool pair = !told && twinOf();
  if (!told) {
    // One shape and one speed for all of a game's streams of one kind, heard from ten of its longest.
    const std::string key = "aica " + kind;
    struct Kind {
      Shape shape;
      double top = 0;
      bool bank = false;
    };
    std::shared_ptr<Kind> its;
    {
      std::lock_guard lock(disc.noteLock);
      if (auto known = disc.notes.find(key); known != disc.notes.end()) its = std::static_pointer_cast<Kind>(known->second);
    }
    if (!its) {
      std::vector<Entry> all;
      for (const Entry& e : disc.files()) if (extensionOf(e.path) == kind && e.size >= 0x8000 && madeUp(e.path) == std::string::npos) all.push_back(e);
      std::sort(all.begin(), all.end(), [](const Entry& x, const Entry& y) { return x.size != y.size ? x.size > y.size : x.path < y.path; });
      std::vector<Entry> heard;
      Signs signs;
      for (const Entry& e : all) {
        const auto other = disc.open(e);
        if (!other || !isAdpcm(*other, 0, e.size)) continue;
        signs.add(*other, 0, e.size), heard.push_back(e);
        if (heard.size() >= 8) break;
      }
      its = std::make_shared<Kind>();
      // (One file of its kind, and not a long one: a bank of short sounds, such as The Next Tetris's SOUND.WAD.)
      its->bank = all.size() < 2 && entry.size < (all_ ? 0x400000 : 0x180000);
      its->shape = pair ? Shape{} : signs.shape();
      std::vector<double> tops;
      std::vector<Tone> tones;
      for (const Entry& e : heard) if (const auto other = disc.open(e)) tops.push_back(top(oneSide(*other, 0, e.size, its->shape))), tones.push_back(toneOf(oneSide(*other, 0, e.size, its->shape, 0x20000)));
      const Tone tone = middleOf(tones);
      std::sort(tops.begin(), tops.end());
      its->top = tops.empty() ? -99 : tops[tops.size() / 2];
      if (std::getenv("DCSAY")) {
        std::fprintf(stderr, "%s: %d channels, block %x, top %.1f dB, bass %.0f Hz edge %.1f top %.1f, %zu heard; alike", kind.c_str(), its->shape.channels, its->shape.block, its->top, tone.bass, tone.edge, tone.top, heard.size());
        for (const double v : signs.same) std::fprintf(stderr, " %.2f", v / std::max(1, signs.places));
        std::fprintf(stderr, "; drift");
        for (const double v : signs.drift) std::fprintf(stderr, " %.1f", v / std::max(1, signs.places));
        std::fprintf(stderr, "\n");
      }
      std::lock_guard lock(disc.noteLock);
      disc.notes[key] = its;
    }
    if (its->bank) return false;
    if (!pair) shape = its->shape;
    sound.rate = its->top > -31 ? 22050 : 44100, sound.guessed = true;
  }
  const int64_t turn = shape.channels > 1 && shape.block ? int64_t(shape.block) * 2 : 1;
  sound.codec = pair ? 'y' : 'a', sound.channels = pair ? 2 : shape.channels, sound.block = shape.block;
  sound.offset = from, sound.size = std::min(entry.size - from, (size + turn - 1) / turn * turn);
  tracks.push_back(rawTrack(entry.path, sound, titled(entry.path, pair)));
  return true;
}

bool dreamcastStreams(Container& disc, const Entry& entry, std::vector<Track>& tracks) { return dreamcastSound(disc, entry, tracks, false); }

// --- The Saturn ---
//
// 16-bit samples, high byte first, as they are (Street Fighter Alpha 2's .MUS, Astal's .P16, Night Warriors' .BIN), one
// channel, two in turns of a sample, or two in blocks. A real sound goes smoothly from sample to sample, lies on both
// sides of nothing and makes no sense read the other way round; pictures and programs fail one of the three. Where the
// channels change over in blocks, the sound jumps. A few games save space with 8-bit samples (Courier Crisis, Madden 98).
// And sound files under names that do not say so: Sega's own FILM (Myst's .SND) and AIFF (Sankyo Fever's .ZZZ).

namespace {

bool isSaturn(Container& container) {
  std::lock_guard lock(container.noteLock);
  auto& note = container.notes["is saturn"];
  if (!note) {
    bool saturn = false;
    if (const auto image = container.image()) {
      uint8_t head[32] = {};
      if (image->read(0, head, sizeof head)) saturn = !std::memcmp(head, "SEGA SEGASATURN", 15) || !std::memcmp(head + 16, "SEGA SEGASATURN", 15);
    }
    note = std::make_shared<bool>(saturn);
  }
  return *std::static_pointer_cast<bool>(note);
}

// How the samples are written.
enum class Way { High, Low, Eight, Sign };  // 16 bits, high byte first or low byte first; 8 bits; 8 bits, a sign and a size
bool byteWide(Way way) { return way == Way::Eight || way == Way::Sign; }

std::vector<float> samplesOf(const std::vector<uint8_t>& b, Way way) {
  if (way == Way::Sign) {
    std::vector<float> out(b.size());
    for (size_t i = 0; i < out.size(); ++i) out[i] = b[i] == 0xFF ? 0.0f : b[i] & 0x80 ? -float(b[i] & 0x7F) : float(b[i]);
    return out;
  }
  if (way == Way::Eight) {
    std::vector<float> out(b.size());
    for (size_t i = 0; i < out.size(); ++i) out[i] = float(int8_t(b[i]));
    return out;
  }
  const bool big = way == Way::High;
  std::vector<float> out(b.size() / 2);
  for (size_t i = 0; i < out.size(); ++i) out[i] = float(big ? int16_t(b[2 * i] << 8 | b[2 * i + 1]) : int16_t(b[2 * i] | b[2 * i + 1] << 8));
  return out;
}

// What a stretch of 16-bit samples is like: how alike neighbours are (`near`) and every other one (`far`).
struct Pcm {
  double near = 0, far = 0, middle = 0, loud = 0, above = 0;
};
Pcm pcmOf(const std::vector<float>& s) {
  Pcm p;
  double sum = 0, all = 0, one = 0, two = 0;
  size_t up = 0, not0 = 0;
  for (const float v : s) sum += v, up += v > 0, not0 += v != 0;
  p.middle = sum / double(s.size()), p.above = not0 ? double(up) / double(not0) : 0;
  for (size_t i = 2; i < s.size(); ++i) {
    const double v = s[i] - p.middle;
    all += v * v, one += v * (s[i - 1] - p.middle), two += v * (s[i - 2] - p.middle);
  }
  p.loud = std::sqrt(all / double(s.size()));
  if (all > 0) p.near = one / all, p.far = two / all;
  return p;
}

struct PcmKind {
  bool sound = false;
  Way way = Way::High;
  int channels = 1, block = 0;  // block 0 with two channels: a sample each
  int start = 0;                // where the first block begins (Astra Superstars: a header of 0x800 bytes)
  bool slow = false;            // 22,050 rather than 44,100
  bool slower = false;          // 11,025
  int heard = 0;
};

constexpr size_t kPcmTake = 0x10000;

// Whether this file is such a sound: in most places that are not silent.
bool isPcm(Source& file, int64_t size, Way way) {
  const bool eight = byteWide(way);
  std::vector<uint8_t> b(0x4000);
  int sung = 0, places = 0;
  for (const double part : {0.06, 0.2, 0.35, 0.5, 0.65, 0.8, 0.93}) {
    const int64_t at = int64_t(double(size - int64_t(b.size())) * part) & ~int64_t(3);
    if (at < 0 || !file.read(at, b.data(), b.size())) return false;
    const auto s = samplesOf(b, way);
    const Pcm p = pcmOf(s);
    if (p.loud < (eight ? 2 : 40)) continue;
    ++places;
    if (way == Way::Sign) {
      // (Read as plain bytes it leaps from one end to the other wherever the sound changes sides; and the chip's mark never stands in it.)
      if (std::count(b.begin(), b.end(), uint8_t(0xFF)) > 2 || std::fabs(p.middle) > 0.3 * p.loud || p.above < 0.25 || p.above > 0.75) continue;
      auto high = std::vector<float>(b.begin(), b.end());
      const double own = 1 - std::max(p.near, p.far), other = 1 - std::max(pcmOf(samplesOf(b, Way::Eight)).near, pcmOf(high).near);
      sung += own < 0.62 * other && own < 0.6;
      continue;
    }
    if (std::max(p.near, p.far) < (eight ? 0.75 : 0.6) || std::fabs(p.middle) > 0.3 * p.loud || p.above < 0.25 || p.above > 0.75) continue;
    if (eight) {
      // (A picture's bytes: smoother read as 0 to 255, jumping from one end to the other, or not gathered around nothing.)
      auto plain = s;
      size_t leaps = 0, within = 0;
      for (size_t i = 0; i < s.size(); ++i) {
        if (plain[i] < 0) plain[i] += 256;
        leaps += i && std::fabs(s[i] - s[i - 1]) > 128, within += std::fabs(s[i]) < p.loud;
      }
      const Pcm q = pcmOf(plain);
      const double near0 = double(within) / double(s.size());
      if (leaps > s.size() / 1000 || std::max(q.near, q.far) > std::max(p.near, p.far) - 0.08 || near0 < 0.58 || near0 > 0.92) continue;
      ++sung;
      continue;
    }
    const Pcm q = pcmOf(samplesOf(b, way == Way::High ? Way::Low : Way::High));
    if (std::max(q.near, q.far) > std::max(p.near, p.far) - 0.1) continue;
    ++sung;
  }
  return places >= 3 && sung * 5 >= places * 4;
}

PcmKind kindOf(Container& disc, const std::vector<Entry>& all, Way way, const char* said) {
  PcmKind k;
  k.way = way;
  const size_t wide = byteWide(way) ? 1 : 2;
  constexpr int kJumps[] = {0x200, 0x400, 0x800, 0x1000, 0x2000, 0x4000, 0x8000};
  constexpr int kPhase = 0x200;
  std::array<std::vector<double>, std::size(kJumps)> jumps, joins;
  for (size_t j = 0; j < std::size(kJumps); ++j) jumps[j].assign(size_t(std::max(1, kJumps[j] / kPhase)), 0), joins[j] = jumps[j];
  std::vector<double> near, far;
  std::vector<Tone> tones;
  int looked = 0, places = 0, twins = 0;
  for (const Entry& e : all) {
    if (looked >= 8 || (looked >= 4 && !k.heard)) break;
    const auto file = disc.open(e);
    if (!file) continue;
    ++looked;
    if (!isPcm(*file, e.size, way)) continue;
    ++k.heard;
    for (const double part : {0.3, 0.6}) {
      std::vector<uint8_t> b(size_t(std::min<int64_t>(e.size, int64_t(kPcmTake) * 4)));
      const int64_t at = int64_t(double(e.size - int64_t(b.size())) * part) / 0x10000 * 0x10000;
      if (!file->read(at, b.data(), b.size())) continue;
      const auto s = samplesOf(b, way);
      const Pcm p = pcmOf(s);
      if (p.loud < (wide == 1 ? 2 : 40)) continue;
      near.push_back(p.near), far.push_back(p.far);
      double within = 0, between = 0;
      for (size_t i = 0; i + 2 < s.size(); i += 2) within += std::fabs(s[i] - s[i + 1]), between += std::fabs(s[i + 1] - s[i + 2]);
      twins += std::min(within, between) < 0.6 * std::max(within, between);  // (a header may shift the pairs)
      // How far it jumps where a block of each size would end, against anywhere.
      std::vector<float> steps;
      for (size_t i = 1; i < s.size(); i += 7) steps.push_back(std::fabs(s[i] - s[i - 1]));
      std::nth_element(steps.begin(), steps.begin() + int64_t(steps.size() / 2), steps.end());
      const double usual = steps[steps.size() / 2] + (wide == 1 ? 0.3 : 1);
      ++places;
      auto score = [&](std::vector<float>& of) {
        std::nth_element(of.begin(), of.begin() + int64_t(of.size() / 2), of.end());
        return std::log2(of[of.size() / 2] / usual + 0.25);
      };
      // Blocks of each size, from each place: with the right ones each side goes on smoothly from block to block, while
      // the file itself jumps where one side gives way to the other.
      for (size_t j = 0; j < std::size(kJumps); ++j) {
        const size_t block = size_t(kJumps[j]) / wide;
        for (size_t p = 0; p < jumps[j].size(); ++p) {
          std::vector<float> on, over;
          for (size_t i = p * kPhase / wide + block; i + 2 * block < s.size(); i += block) on.push_back(std::fabs(s[i + block] - s[i - 1]));
          for (size_t i = p * kPhase / wide + block; i < s.size(); i += 2 * block) over.push_back(std::fabs(s[i] - s[i - 1]));
          if (on.size() < 3 || over.size() < 2) continue;
          joins[j][p] += score(on), jumps[j][p] += score(over);
        }
      }
    }
  }
  if (!k.heard || !places || k.heard * 2 < looked) return k;
  k.sound = true;
  auto middle = [](std::vector<double> v) { std::sort(v.begin(), v.end()); return v[v.size() / 2]; };
  const double n = middle(near), f = middle(far);
  size_t size = 0, from = 0;
  for (size_t j = 0; j < std::size(kJumps); ++j) {
    // (The beginning of the file, unless another place is clearly better.)
    for (size_t p = 0; p < joins[j].size(); ++p) if (joins[j][p] < joins[size][from] - 0.15 * places) size = j, from = p;
  }
  const double smooth = joins[size][from] / places, jumped = jumps[size][from] / places;
  // (Nearly the same in both ears, so every sample comes about twice: Slam Dunk's ALART.DA.)
  if ((n < 0.95 && 1 - f < 0.75 * (1 - n)) || twins * 2 > places) {
    k.channels = 2;
  } else {
    // (Street Fighter Alpha 2: 0.4 against 2.6; a single channel: nothing under 1.5.)
    if (smooth < 1.1 && jumped > smooth + 0.7) k.channels = 2, k.block = kJumps[size], k.start = int(from) * kPhase;
  }
  // One channel's sound, for its band.
  for (const Entry& e : all) {
    if (tones.size() >= 6) break;
    const auto file = disc.open(e);
    if (!file || !isPcm(*file, e.size, way)) continue;
    std::vector<uint8_t> b(size_t(std::min<int64_t>(e.size, int64_t(kPcmTake) * 32)));
    if (!file->read(int64_t(double(e.size - int64_t(b.size())) * 0.45) / 0x10000 * 0x10000, b.data(), b.size())) continue;
    const auto s = samplesOf(b, way);
    std::vector<float> one;
    if (k.channels == 1) one = s;
    else if (!k.block) for (size_t i = 0; i < s.size(); i += 2) one.push_back(s[i]);
    else for (size_t i = size_t(k.start) / wide; i < s.size(); ++i) if ((i * wide - size_t(k.start)) / size_t(k.block) % 2 == 0) one.push_back(s[i]);
    tones.push_back(toneOf(one));
  }
  // (NHL Powerplay '96: 70 Hz, 2 dB, -28 dB, and the same theme lasts as long at 22,050 on the PlayStation. Street Fighter
  // Zero 3: 48 Hz, 11 dB, -30 dB. Astra Superstars: 70 Hz, 7 dB, -26 dB; at 22,050 its fight songs would take 145 seconds.)
  const Tone t = middleOf(tones);
  k.slow = t.top > -31 && (t.bass > 90 || (t.bass > 52 && t.edge < 5));
  // (8 bits hiss: only the bass tells. Nobody saved a bit and kept 44,100.)
  if (wide == 1) k.slow = true, k.slower = t.bass > 136;
  if (std::getenv("DCSAY")) {
    std::fprintf(stderr, "%s: %d of %d heard, %s, %d channels, block %x from %x, near %.3f far %.3f, bass %.0f Hz edge %.1f top %.1f dB%s; best %x from %x: goes on %.1f, jumps %.1f\n", said, k.heard, looked, way == Way::High ? "high byte first" : way == Way::Low ? "low byte first" : "8 bits", k.channels, k.block, k.start, n, f, t.bass, t.edge, t.top, k.slower ? " (11,025)" : k.slow ? " (22,050)" : "", kJumps[size], int(from) * kPhase, smooth, jumped);
  }
  return k;
}

} // namespace

namespace {

// The samples of an AIFF file, which is `sound` then.
bool aiffSound(Source& file, RawSound& sound) {
  uint8_t h[26];
  if (!file.read(0, h, 12) || std::memcmp(h, "FORM", 4) || std::memcmp(h + 8, "AIFF", 4)) return false;
  sound = {};
  sound.codec = 'b', sound.block = 0;
  bool said = false;
  for (int64_t at = 12; file.read(at, h, 8);) {
    const int64_t size = be32(h + 4);
    if (!std::memcmp(h, "COMM", 4) && size >= 18 && file.read(at, h, 26)) {
      // (The speed is an 80-bit number: 0x400E and its first 16 bits for 32,768 to 65,535.)
      const int power = (h[16] << 8 | h[17]) - 0x400E, channels = h[8] << 8 | h[9];
      if ((h[14] << 8 | h[15]) != 16 || channels < 1 || channels > 2 || power > 0 || power < -3) return false;
      sound.channels = channels, sound.rate = (h[18] << 8 | h[19]) >> -power, sound.block = channels > 1 ? 2 : 0, said = true;
    } else if (!std::memcmp(h, "SSND", 4) && size > 8) {
      sound.offset = at + 16, sound.size = std::min(size - 8, file.size() - at - 16) / (2 * std::max(1, sound.channels)) * (2 * std::max(1, sound.channels));
      return said && sound.size > 0;
    }
    at += 8 + size + (size & 1);
  }
  return false;
}

// Konami's songs are AIFF files side by side: the intro ".1" and what goes round after it, ".2", or ".2" and ".3" in turn
// (Gradius Deluxe Pack, Parodius, Sexy Parodius: there an older loop mark was left behind each file's samples, so the files'
// own marks are no use). The parts from this one on.
struct KonamiPart {
  std::shared_ptr<Source> file;
  RawSound sound;
};
std::vector<KonamiPart> konamiParts(Container& disc, const std::string& path) {
  std::vector<KonamiPart> parts;
  const std::string stem = path.substr(0, path.size() - 1);
  for (char part = path.back(); part <= '9'; ++part) {
    const Entry* e = disc.find(stem + part);
    KonamiPart p;
    p.file = e ? disc.open(*e) : nullptr;
    if (!p.file || !aiffSound(*p.file, p.sound) || (!parts.empty() && (p.sound.rate != parts[0].sound.rate || p.sound.channels != parts[0].sound.channels))) break;
    parts.push_back(std::move(p));
  }
  return parts;
}

bool konamiSong(Container& disc, const Entry& entry, Source& file, std::vector<Track>& tracks) {
  const std::string kind = extensionOf(entry.path);
  if (kind.size() != 1 || kind[0] < '1' || kind[0] > '9') return false;
  RawSound sound, before;
  if (!aiffSound(file, sound)) return false;
  const std::string stem = entry.path.substr(0, entry.path.size() - 1);
  if (kind[0] > '1') {
    const Entry* other = disc.find(stem + char(kind[0] - 1));
    const auto first = other ? disc.open(*other) : nullptr;
    if (first && aiffSound(*first, before) && before.rate == sound.rate && before.channels == sound.channels) return true;  // (listed with it)
  }
  const auto parts = konamiParts(disc, entry.path);
  if (parts.size() > 1) {
    sound.codec = 'g', sound.count = 0, sound.loopStart = sound.size / (2 * sound.channels);
    for (const KonamiPart& p : parts) sound.count += p.sound.size / (2 * sound.channels);
    sound.loopEnd = sound.count;
  } else if (kind[0] > '1' && sound.samples() >= int64_t(sound.rate) * 10) {
    sound.loopStart = 0, sound.loopEnd = sound.samples();
  }
  tracks.push_back(rawTrack(entry.path, sound, titled(stem.substr(0, stem.size() - 1))));
  return true;
}

} // namespace

std::shared_ptr<Source> openParts(Container& disc, const std::string& path, const RawSound& sound) {
  struct Parts : Source {
    std::vector<KonamiPart> all;
    int64_t total = 0;
    int64_t size() const override { return total; }
    bool read(int64_t offset, void* destination, size_t length) override {
      if (offset < 0 || offset > total || int64_t(length) > total - offset) return false;
      auto* out = static_cast<uint8_t*>(destination);
      for (const KonamiPart& p : all) {
        if (!length) break;
        if (offset < p.sound.size) {
          const size_t take = size_t(std::min<int64_t>(int64_t(length), p.sound.size - offset));
          if (!p.file->read(p.sound.offset + offset, out, take)) return false;
          out += take, length -= take, offset = 0;
        } else {
          offset -= p.sound.size;
        }
      }
      return !length;
    }
  };
  auto parts = std::make_shared<Parts>();
  if (sound.codec == 'j') {
    for (const Entry* e : letteredParts(disc, path)) {
      KonamiPart p;
      p.file = disc.open(*e), p.sound.size = e->size / 4 * 4;
      if (!p.file) return nullptr;
      parts->all.push_back(std::move(p));
    }
  } else {
    parts->all = konamiParts(disc, path);
  }
  for (const KonamiPart& p : parts->all) parts->total += p.sound.size;
  RawSound plain = sound;
  plain.codec = sound.codec == 'j' ? 's' : 'b', plain.offset = 0, plain.size = parts->total;
  return plain.count > 0 && plain.count * 2 * plain.channels == parts->total ? openRaw(parts, plain) : nullptr;
}

const char* saturnDisguise(Container& disc, const Entry& entry) {
  if (entry.size < 0x800 || madeUp(entry.path) != std::string::npos || !isSaturn(disc)) return nullptr;
  const std::string kind = extensionOf(entry.path);
  for (const char* own : {"aif", "aiff", "aifc", "wav"}) if (kind == own) return nullptr;
  const auto file = disc.open(entry);
  uint8_t h[0x20];
  if (!file || !file->read(0, h, sizeof h)) return nullptr;
  return !std::memcmp(h, "FORM", 4) && (!std::memcmp(h + 8, "AIFF", 4) || !std::memcmp(h + 8, "AIFC", 4)) ? "aiff" : nullptr;
}

// Files of plain samples without a header, written in one of these ways.
static bool plainStreams(Container& disc, const Entry& entry, const std::string& kind, const std::vector<Way>& ways, std::vector<Track>& tracks) {
  if (entry.size < 0x10000) return false;
  for (const char* no : {"cpk", "avi", "sfd", "adx", "aif", "aiff", "aifc", "wav", "mpg", "mov", "ton", "tsk", "exb", "dsp", "seq", "xa", "adp", "vag"}) if (kind == no) return false;
  // (A disc's files without an ending: those of one folder go together.)
  const size_t slash = entry.path.rfind('/');
  const std::string group = kind.empty() ? " " + (slash == std::string::npos ? std::string() : entry.path.substr(0, slash)) : kind;
  std::shared_ptr<PcmKind> its;
  const std::string key = "pcm " + group;
  {
    std::lock_guard lock(disc.noteLock);
    if (const auto known = disc.notes.find(key); known != disc.notes.end()) its = std::static_pointer_cast<PcmKind>(known->second);
  }
  if (!its) {
    std::vector<Entry> all;
    for (const Entry& e : disc.files()) {
      if (extensionOf(e.path) != kind || e.size < 0x20000 || madeUp(e.path) != std::string::npos) continue;
      if (kind.empty() && e.path.substr(0, e.path.rfind('/') == std::string::npos ? 0 : e.path.rfind('/')) != group.substr(1)) continue;
      all.push_back(e);
    }
    // (From all sizes: the longest may be the films.)
    std::sort(all.begin(), all.end(), [](const Entry& x, const Entry& y) { return x.size != y.size ? x.size > y.size : x.path < y.path; });
    std::vector<Entry> some;
    for (size_t i = 0, n = std::min<size_t>(16, all.size()); i < n; ++i) some.push_back(all[i * all.size() / n]);
    its = std::make_shared<PcmKind>();
    for (const Way way : ways) if (!its->sound) *its = kindOf(disc, some, way, key.c_str());
    std::lock_guard lock(disc.noteLock);
    disc.notes[key] = its;
  }
  if (!its->sound) return false;
  const auto file = disc.open(entry);
  if (!file || !isPcm(*file, entry.size, its->way)) return false;
  RawSound sound;
  const int wide = byteWide(its->way) ? 1 : 2;
  sound.codec = its->way == Way::High ? 'b' : its->way == Way::Low ? 's' : its->way == Way::Sign ? 'm' : 'e', sound.channels = its->channels, sound.block = its->channels > 1 ? (its->block ? its->block : wide) : 0;
  sound.rate = its->way == Way::Sign ? chipSpeed(entry.path) : its->slower ? 11025 : its->slow ? 22050 : 44100, sound.guessed = true;
  sound.offset = its->start;
  sound.size = trimmed(*file, sound.offset, entry.size - sound.offset);
  const int64_t round = sound.block > wide ? 2 * sound.block : 4;
  sound.size = std::min(entry.size - sound.offset, (sound.size + round - 1) / round * round);
  tracks.push_back(rawTrack(entry.path, sound, titled(entry.path)));
  return true;
}

// A file of many songs one after another (Twinkle Star Sprites' TSS.STR, two and a half hours): cut where it is quite still for
// a quarter of a second.
static std::vector<RawSound> cutWhereStill(Source& file, const RawSound& whole) {
  constexpr int64_t kSector = 2048;
  std::vector<uint8_t> b(size_t(kSector) * 256);
  std::vector<RawSound> parts;
  const double aSecond = double(whole.rate) * whole.channels * (whole.codec == 'a' ? 0.5 : whole.codec == 'e' ? 1 : 2);
  const int64_t turn = whole.channels > 1 && whole.block ? int64_t(whole.block) * 2 : 4, least = std::max<int64_t>(1, std::llround(aSecond / 4 / kSector));
  int64_t begin = -1, still = 0;
  const auto close = [&](int64_t end) {
    if (begin < 0 || double(end - begin) < aSecond) return;
    RawSound part = whole;
    part.offset = whole.offset + (begin - whole.offset) / turn * turn, part.size = std::min(whole.offset + whole.size - part.offset, (end - part.offset + turn - 1) / turn * turn);
    parts.push_back(part);
  };
  const int64_t end = whole.offset + whole.size;
  for (int64_t at = whole.offset; at < end; at += int64_t(b.size())) {
    const size_t have = size_t(std::min<int64_t>(int64_t(b.size()), end - at));
    if (!file.read(at, b.data(), have)) return {};
    for (size_t s = 0; s < have; s += size_t(kSector)) {
      const size_t to = std::min(have, s + size_t(kSector));
      size_t odd = 0;
      if (whole.codec == 'a') for (size_t i = s; i < to; ++i) odd += (b[i] & 0x77) != 0;
      else if (whole.codec == 'e') for (size_t i = s; i < to; ++i) odd += std::abs(int(int8_t(b[i]))) > 1;
      else for (size_t i = s; i + 1 < to; i += 2) odd += std::abs(int(int16_t(b[i] | b[i + 1] << 8))) > 8;
      const int64_t here = at + int64_t(s);
      if (odd * 200 <= to - s) {
        if (++still == least) close(here - (least - 1) * kSector), begin = -1;
      } else {
        if (begin < 0) begin = std::max(whole.offset, here - (still ? kSector : 0));
        still = 0;
      }
    }
  }
  close(end - still * kSector);
  return parts;
}

// A Dreamcast disc that gave hardly any music, looked through once more: ADPCM and plain samples in files of any name.
bool dreamcastPlain(Container& disc, const Entry& entry, std::vector<Track>& tracks) {
  if (entry.size < 0x40000 || madeUp(entry.path) != std::string::npos || entry.path.rfind("CD-DA/", 0) == 0 || !isDreamcast(disc)) return false;
  const std::string kind = extensionOf(entry.path);
  for (const char* no : {"pvr", "exe", "dll", "ttf", "bmp", "jpg", "mpg", "sfd", "adx", "afs", "wav", "ahx", "mlt", "msb", "mpb", "osb", "drv", "pvm", "nj", "njm", "vq", "cpk", "wmv", "sml", "m1v", "smk", "avi", "gdf", "iso", "zip"}) if (kind == no) return false;
  if (entry.path.find("1ST_READ") != std::string::npos || entry.path.find("WINCE") != std::string::npos) return false;
  // (The spoken warning for CD players; commentators and voices.)
  if (kind == "da" && entry.size < (16 << 20)) return false;
  const std::string low = lowerCase(entry.path);
  for (const char* no : {"comm", "chat", "pbp", "voice", "speech", "talk"}) if (low.find(no) != std::string::npos) return false;
  const size_t before = tracks.size();
  if (!dreamcastSound(disc, entry, tracks, true) && !plainStreams(disc, entry, kind, {Way::Low, Way::Eight}, tracks)) return false;
  // (A few long stretches in a big file are a sports game's talk, not its songs: those fill their file.)
  int64_t covered = 0;
  for (size_t i = before; i < tracks.size(); ++i) {
    RawSound part;
    const size_t at = tracks[i].file.rfind("/@");
    if (at != std::string::npos && rawFrom(tracks[i].file.substr(at + 2), part) && double(part.samples()) / part.rate >= 30) covered += part.size;
  }
  if (tracks.size() > before + 200 || (entry.size > (16 << 20) && covered < entry.size / 2)) return tracks.resize(before), false;
  if (tracks.size() != before + 1 || tracks[before].sampleRate <= 0 || double(tracks[before].samples) / tracks[before].sampleRate < 900) return true;
  RawSound whole;
  const auto file = disc.open(entry);
  const size_t at = tracks[before].file.rfind("/@");
  if (!file || at == std::string::npos || !rawFrom(tracks[before].file.substr(at + 2), whole)) return true;
  const std::vector<RawSound> parts = cutWhereStill(*file, whole);
  if (parts.size() < 2) return true;
  tracks.pop_back();
  int64_t songs = 0;
  for (const RawSound& part : parts) if (double(part.samples()) / part.rate >= 30) songs += part.size;
  if (songs < whole.size / 2 || parts.size() > 200) return false;
  int number = 0;
  for (const RawSound& part : parts) {
    ++number;
    if (double(part.samples()) / part.rate >= 1) tracks.push_back(rawTrack(entry.path, part, titled(entry.path) + " " + std::to_string(number)));
  }
  return true;
}

bool saturnStreams(Container& disc, const Entry& entry, std::vector<Track>& tracks) {
  if (entry.size < 0x8000 || madeUp(entry.path) != std::string::npos || !isSaturn(disc)) return false;
  const std::string kind = extensionOf(entry.path);
  if (const auto film = disc.open(entry)) {
    RawSound sound;
    if (filmSound(*film, sound)) {
      tracks.push_back(rawTrack(entry.path, sound, titled(entry.path)));
      return true;
    }
    if (konamiSong(disc, entry, *film, tracks)) return true;
    char first[4] = {};
    if (film->read(0, first, 4) && (!std::memcmp(first, "FORM", 4) || !std::memcmp(first, "RIFF", 4))) return false;
  }
  return plainStreams(disc, entry, kind, {Way::High, Way::Low, Way::Eight}, tracks);
}

// The Sega CD: samples as its sound chip takes them (segacd.cpp), plain or with a small header.
bool segaCdStreams(Container& disc, const Entry& entry, std::vector<Track>& tracks) {
  if (entry.size < 0x8000 || madeUp(entry.path) != std::string::npos || entry.path.rfind("CD-DA/", 0) == 0 || !isSegaCd(disc)) return false;
  return packetFilm(disc, entry, tracks) || chipHead(disc, entry, tracks) || plainStreams(disc, entry, extensionOf(entry.path), {Way::Sign}, tracks);
}

} // namespace gamemusic
