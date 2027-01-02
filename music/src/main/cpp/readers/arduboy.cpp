#include "arduboy.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <numeric>
#include <set>

#include "readers.h"

namespace gamemusic {
namespace {

constexpr int kRate = 44100;
constexpr double kFade = 8;
constexpr size_t kFlash = 0x8000, kVectors = 0xAC;
using Bytes8 = std::vector<uint8_t>;

class Program : public Source {
public:
  explicit Program(Bytes8 b) : bytes(std::move(b)) {}
  int64_t size() const override { return int64_t(bytes.size()); }
  bool read(int64_t offset, void* out, size_t length) override {
    if (offset < 0 || offset + int64_t(length) > size()) return false;
    std::memcpy(out, &bytes[size_t(offset)], length);
    return true;
  }
  const Bytes8 bytes;
};

// Lines of ":", how many bytes, where to, a kind (0: bytes, 1: the end, 2 and 4: what is added to the place), the bytes, a sum.
Bytes8 programOf(const std::string& text) {
  Bytes8 out(kFlash, 0xFF);
  size_t top = 0, base = 0, lines = 0;
  const auto digit = [](char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'A' && c <= 'F' ? c - 'A' + 10 : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1; };
  for (size_t i = 0; i < text.size();) {
    size_t end = text.find('\n', i);
    if (end == std::string::npos) end = text.size();
    Bytes8 r;
    if (text[i] == ':') for (size_t k = i + 1; k + 1 < end + 1 && k + 1 < text.size(); k += 2) {
      const int a = digit(text[k]), b = digit(text[k + 1]);
      if (a < 0 || b < 0) break;
      r.push_back(uint8_t(a << 4 | b));
    }
    i = end + 1;
    if (r.size() < 5 || r.size() < size_t(r[0]) + 5) continue;
    if (uint8_t(std::accumulate(r.begin(), r.begin() + r[0] + 5, 0u)) != 0) return {};
    ++lines;
    const size_t to = base + (size_t(r[1]) << 8 | r[2]);
    if (r[3] == 1) break;
    if (r[3] == 2 && r[0] == 2) base = (size_t(r[4]) << 8 | r[5]) << 4;
    if (r[3] == 4 && r[0] == 2) base = (size_t(r[4]) << 8 | r[5]) << 16;
    if (r[3] == 0) for (size_t k = 0; k < r[0]; ++k) if (to + k < kFlash) out[to + k] = r[4 + k], top = std::max(top, to + k + 1);
  }
  if (lines < 16) return {};
  out.resize(top);
  return out;
}

struct Note { double at; int voice; double pitch; bool loud; };  // pitch 0: that voice ends
struct Song { size_t from = 0, end = 0; bool score = false, loops = false; double seconds = 0; std::vector<Note> notes; };

double pitchOf(int key) { return 440 * std::pow(2.0, (key - 69) / 12.0); }

bool scoreAt(const Bytes8& b, size_t i, Song& s) {
  s = Song(), s.from = i, s.score = true;
  double t = 0;
  while (i < b.size()) {
    const int c = b[i];
    if (c == 0xF0 || c == 0xE0) return s.end = i + 1, s.loops = c == 0xE0, s.seconds = t, true;
    if ((c & 0xF0) == 0x90 && (c & 15) < 4) {
      if (i + 1 >= b.size() || b[i + 1] > 127) return false;
      s.notes.push_back({t, c & 15, pitchOf(b[i + 1]), true}), i += 2;
    } else if ((c & 0xF0) == 0x80 && (c & 15) < 4) {
      s.notes.push_back({t, c & 15, 0, true}), ++i;
    } else if (c < 0x80 && i + 1 < b.size()) {
      const int ms = c << 8 | b[i + 1];
      if (ms > 12000) return false;
      t += ms / 1000.0, i += 2;
    } else return false;
  }
  return false;
}

bool tonesAt(const Bytes8& b, size_t i, Song& s) {
  s = Song(), s.from = i;
  double t = 0;
  while (i + 2 <= b.size()) {
    const int f = b[i] | b[i + 1] << 8;
    if (f == 0x8000 || f == 0x8001) return s.end = i + 2, s.loops = f == 0x8001, s.seconds = t, true;
    if (i + 4 > b.size()) return false;
    const int d = b[i + 2] | b[i + 3] << 8, hz = f & 0x7FFF;
    if ((hz && (hz < 16 || hz > 12000)) || d > 12000 || !d) return false;
    s.notes.push_back({t, 0, double(hz), (f & 0x8000) != 0});
    t += d / 1024.0, i += 4;
  }
  return false;
}

// The places the program names: two halves loaded into a pair of registers one after the other, or a word of a table.
void placesIn(const Bytes8& b, std::set<size_t>& loaded, std::set<size_t>& words) {
  const size_t n = b.size() / 2;
  const auto word = [&](size_t i) { return uint32_t(b[2 * i] | b[2 * i + 1] << 8); };
  const auto value = [](uint32_t o) { return (o & 15) | (o >> 4 & 0xF0); };
  for (size_t i = 0; i < n; ++i) {
    const uint32_t o = word(i);
    if (o >> 12 != 14 || (o >> 4 & 1)) continue;
    for (size_t j = i + 1; j < n && j < i + 7; ++j) {
      const uint32_t q = word(j);
      if (q >> 12 != 14) continue;
      if ((q >> 4 & 15) == (o >> 4 & 15) + 1) { loaded.insert(value(o) | value(q) << 8); break; }
      if ((q >> 4 & 15) == (o >> 4 & 15)) break;
    }
  }
  for (size_t i = 0; i + 1 < b.size(); ++i) words.insert(size_t(b[i] | b[i + 1] << 8));
}

struct Judged { int notes = 0, pitches = 0; double middle = 0; bool scale = false; };
Judged judge(const Song& s) {
  Judged j;
  std::set<int> keys;
  std::vector<double> all;
  for (const Note& n : s.notes) if (n.pitch > 0) all.push_back(69 + 12 * std::log2(n.pitch / 440));
  j.notes = int(all.size());
  // (Whatever it is tuned to. Pitches are whole numbers: the low ones can't be more exact.)
  int in = 0;
  double tuned = 0;
  for (int shift = 0; shift < 20; ++shift) {
    int fit = 0;
    for (const double key : all) {
      const double off = key - shift / 20.0, hz = 440 * std::pow(2.0, (key - 69) / 12);
      fit += std::fabs(off - std::round(off)) < 0.1 + 12 * std::log2(1 + 0.6 / hz);
    }
    if (fit > in) in = fit, tuned = shift / 20.0;
  }
  for (const double key : all) keys.insert(int(std::lround(key - tuned)));
  if (!all.empty()) std::nth_element(all.begin(), all.begin() + ptrdiff_t(all.size() / 2), all.end()), j.middle = all[all.size() / 2];
  j.pitches = int(keys.size()), j.scale = in * 10 >= j.notes * 9;
  return j;
}

// A tune comes back to its notes, and most of them can be heard: bytes of the program that happen to look like a list don't.
bool tuneful(const Song& s, const Judged& j) {
  return j.scale && j.pitches >= 4 && j.notes >= 8 && j.notes * 2 >= j.pitches * 3 && j.middle > 25 && j.middle < 105 && s.seconds / j.notes < 2;
}

std::vector<Song> songsIn(const Bytes8& b) {
  std::set<size_t> loaded, words;
  placesIn(b, loaded, words);
  std::vector<Song> out;
  Song s;
  for (const bool score : {true, false}) {
    std::map<size_t, Song> byEnd;
    for (size_t i = kVectors; i + 6 < b.size(); ++i) {
      const bool named = loaded.count(i);
      if ((!named && !words.count(i)) || (score && ((b[i] & 0xF0) != 0x90 || (b[i] & 15) > 3))) continue;
      if (!(score ? scoreAt(b, i, s) : tonesAt(b, i, s)) || byEnd.count(s.end)) continue;
      const Judged j = judge(s);
      if (j.notes < 3 || s.seconds < 0.1 || s.seconds > 900) continue;
      // (By a table's word alone it has to look like a tune.)
      const bool tune = tuneful(s, j);
      if (!tune && (!named || s.seconds > 5)) continue;
      byEnd.emplace(s.end, s);
    }
    for (auto& x : byEnd) out.push_back(std::move(x.second));
  }
  std::sort(out.begin(), out.end(), [](const Song& x, const Song& y) { return x.from < y.from; });
  return out;
}

const Bytes8* bytesOf(Source& s) { const auto* p = dynamic_cast<const Program*>(&s); return p ? &p->bytes : nullptr; }
Bytes8 allOf(Source& s) {
  if (const Bytes8* b = bytesOf(s)) return *b;
  Bytes8 out(size_t(std::min<int64_t>(s.size(), int64_t(kFlash))));
  if (!s.read(0, out.data(), out.size())) out.clear();
  return out;
}

// Two pins with a small loudspeaker between them: a square wave each.
class ArduPlayer : public PackPlayer {
public:
  ArduPlayer(Song song, bool forever) : song_(std::move(song)), forever_(forever) {
    round_ = std::max<int64_t>(1, std::llround(song_.seconds * kRate));
    length_ = song_.loops ? 2 * round_ + int64_t(kFade * kRate) : round_;
  }
  int rate() const override { return kRate; }
  int64_t position() const override { return at_; }
  int64_t length() const override { return forever_ && song_.loops ? -1 : length_; }
  void seek(int64_t sample) override {
    at_ = std::max<int64_t>(0, sample);
    if (length() >= 0) at_ = std::min(at_, length_);
    for (Voice& v : voices_) v = Voice();
    const int64_t in = song_.loops ? at_ % round_ : at_;
    next_ = 0, slow_ = 0;
    take(in);
  }
  int render(int16_t* stereo, int frames) override {
    int done = 0;
    for (; done < frames; ++done, ++at_) {
      if (length() >= 0 && at_ >= length_) break;
      const int64_t in = song_.loops ? at_ % round_ : at_;
      if (!in) { next_ = 0; for (Voice& v : voices_) v.pitch = 0; }
      take(in);
      double sum = 0;
      for (Voice& v : voices_) if (v.pitch > 0) sum += v.next();
      // (What the loudspeaker does to a level that stays.)
      slow_ += (sum - slow_) * 0.0015;
      double y = (sum - slow_) * 0.3;
      if (length() >= 0 && song_.loops && at_ > length_ - int64_t(kFade * kRate)) y *= double(length_ - at_) / (kFade * kRate);
      stereo[2 * done] = stereo[2 * done + 1] = int16_t(std::clamp(y, -1.0, 1.0) * 32767);
    }
    return done;
  }

private:
  struct Voice {
    double pitch = 0, phase = 0, level = 1;
    // The mean over a sample's time, so that no edge falls between two of them.
    double next() {
      const double step = pitch / kRate, to = phase + step;
      double on = 0;
      const auto high = [](double p) { const double whole = std::floor(p); return whole * 0.5 + std::min(p - whole, 0.5); };
      on = step > 0 ? (high(to) - high(phase)) / step : 0;
      phase = to - std::floor(to);
      return (on * 2 - 1) * level;
    }
  };
  void take(int64_t in) {
    for (; next_ < song_.notes.size() && std::llround(song_.notes[next_].at * kRate) <= in; ++next_) {
      const Note& n = song_.notes[next_];
      Voice& v = voices_[n.voice & 3];
      v.pitch = n.pitch, v.level = n.loud ? 1 : 0.6;
    }
  }
  Song song_;
  bool forever_;
  Voice voices_[4];
  size_t next_ = 0;
  int64_t at_ = 0, round_ = 1, length_ = 0;
  double slow_ = 0;
};

} // namespace

std::unique_ptr<Container> openArduboy(const std::shared_ptr<Source>& image) {
  char head[9];
  if (!image || image->size() < 2000 || image->size() > (1 << 20) || !image->read(0, head, 9) || head[0] != ':') return nullptr;
  std::string text(size_t(image->size()), ' ');
  if (!image->read(0, text.data(), text.size())) return nullptr;
  Bytes8 program = programOf(text);
  // (It begins with the jump the computer starts with.)
  if (program.size() < 0x400 || program[0] != 0x0C || program[1] != 0x94) return nullptr;
  const auto size = int64_t(program.size());
  return std::make_unique<ListedContainer>("Arduboy", std::make_shared<Program>(std::move(program)), std::vector<Entry>{{"rom.avr", 0, size}});
}

std::vector<ArduSong> arduSongs(Source& program) {
  std::vector<ArduSong> out;
  for (const Song& s : songsIn(allOf(program))) {
    const Judged j = judge(s);
    ArduSong a;
    a.at = int(s.from), a.score = s.score, a.seconds = s.seconds, a.loops = s.loops, a.notes = j.notes, a.pitches = j.pitches;
    a.tune = tuneful(s, j);
    out.push_back(a);
  }
  return out;
}

std::unique_ptr<PackPlayer> openArduSong(const std::shared_ptr<Source>& program, int number, bool forever) {
  if (!program) return nullptr;
  const Bytes8 b = allOf(*program);
  Song s;
  // (By its place, not by its number: a better search may find more of them one day.)
  const size_t at = size_t(number);
  if (at < kVectors || at >= b.size()) return nullptr;
  if (!((b[at] & 0xF0) == 0x90 && (b[at] & 15) < 4 && scoreAt(b, at, s) && judge(s).notes >= 3) && !tonesAt(b, at, s)) return nullptr;
  return std::make_unique<ArduPlayer>(std::move(s), forever);
}

} // namespace gamemusic
