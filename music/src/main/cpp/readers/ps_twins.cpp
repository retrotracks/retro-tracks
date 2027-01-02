// Headless PlayStation songs that seem to have one track though they have two or three. Left and right are alike at the same
// moment; woven piece by piece and played as one, the sound is therefore like itself at a distance of exactly one piece. The
// likeness at all distances at once has a single needle there, and folded over two or three pieces it says which of them
// belong together. Where the first piece begins is heard at the joins: there each side goes on smoothly in its next piece.
// The same questions are put to songs whose pieces don't seem to fit, and to long stretches window by window: songs that lie
// behind each other without a gap are told apart by their pieces.
#include <algorithm>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "psadpcm.h"

namespace gamemusic {
namespace {

constexpr int64_t kHeard = 0xF0000;  // bytes of a song that are listened to (with the longest distance they fill 2^21 samples)
constexpr size_t kTurnOf = 1 << 21;
constexpr int kLongest = 0x30000;    // the longest piece

using Wave = std::vector<std::complex<float>>;

// (The turns of every step behind each other, kept while songs are listened to.)
std::shared_ptr<const Wave> turnsOf(size_t n) {
  static std::mutex mutex;
  static std::weak_ptr<const Wave> kept;
  const std::lock_guard<std::mutex> lock(mutex);
  if (auto there = kept.lock(); there && there->size() == n) return there;
  auto made = std::make_shared<Wave>(n);
  for (size_t k = 0; k < n / 2; ++k) {
    const double a = -6.283185307179586 * double(k) / double(n);
    (*made)[n / 2 + k] = {float(std::cos(a)), float(std::sin(a))};
  }
  for (size_t half = n / 4; half; half /= 2) for (size_t k = 0; k < half; ++k) (*made)[half + k] = (*made)[half * 2 + k * 2];
  kept = made;
  return made;
}

void turnInto(Wave& x) {
  const size_t n = x.size();
  const auto turns = turnsOf(n);
  for (size_t i = 1, j = 0; i < n; ++i) {
    size_t bit = n >> 1;
    for (; j & bit; bit >>= 1) j ^= bit;
    j ^= bit;
    if (i < j) std::swap(x[i], x[j]);
  }
  // Steps up to 2^14 values are done stretch by stretch, so that what is worked on stays near.
  constexpr size_t kNear = 1 << 14;
  const auto step = [&](size_t from, size_t to, size_t len) {
    const size_t half = len / 2;
    const float* w = reinterpret_cast<const float*>(turns->data() + half);
    for (size_t i = from; i < to; i += len) {
      float *a = reinterpret_cast<float*>(&x[i]), *b = reinterpret_cast<float*>(&x[i + half]);
      for (size_t k = 0; k < half * 2; k += 2) {
        const float re = b[k] * w[k] - b[k + 1] * w[k + 1], im = b[k] * w[k + 1] + b[k + 1] * w[k];
        b[k] = a[k] - re, b[k + 1] = a[k + 1] - im, a[k] += re, a[k + 1] += im;
      }
    }
  };
  for (size_t from = 0; from < n; from += kNear) for (size_t len = 2; len <= kNear; len <<= 1) step(from, from + kNear, len);
  for (size_t len = kNear * 2; len <= n; len <<= 1) step(0, n, len);
}

struct Twin {
  int piece = 0, tracks = 0;
  int64_t from = 0;              // where the first whole round begins, from the song's beginning
  double high = 0, low = 0;      // the likeness in the pair's piece and in the others
  double votes = 0, needle = 0;  // rounds that say so; how far the needle stands out
  int64_t rounds = 0;

  bool sure() const {
    return piece && high >= 0.05 && std::abs(low) <= 0.35 * high && votes >= (tracks == 2 ? 0.8 : 0.7) && needle >= 8 &&
           (rounds >= 5 || (rounds == 4 && tracks == 2 && votes >= 1 && needle >= 20 && high >= 0.08 && std::abs(low) <= 0.1 * high));
  }
  // (When other songs of the file say the same.)
  bool fits() const {
    const double one = 1.0 / tracks;
    return piece && needle >= 5 && high >= 0.015 && std::abs(low) <= 0.5 * high + 0.005 && (votes - one) * std::sqrt(double(rounds) / (one * (1 - one))) >= 4.5;
  }
};

Twin listen(Source& file, int64_t at, int64_t size, const std::vector<int>& hints) {
  Twin best;
  size = std::min(size, kHeard) / 16 * 16;
  std::vector<uint8_t> data(static_cast<size_t>(size));
  if (size < 0x10000 || !file.read(at, data.data(), data.size())) return best;
  const size_t n = data.size() / 16 * 28;
  std::vector<float> x(n);
  float h1 = 0, h2 = 0;
  for (size_t i = 0; i < data.size() / 16; ++i) psDecode(&data[i * 16], &x[i * 28], h1, h2);
  Wave w(kTurnOf);
  float before = 0;
  for (size_t i = 0; i < n; ++i) w[i] = x[i] - before, before = x[i];
  // Every pitch as loud as the others: then only what is the same in every detail is alike.
  turnInto(w);
  {
    const size_t half = kTurnOf / 2;
    std::vector<double> sum(half + 2);
    for (size_t k = 0; k <= half; ++k) sum[k + 1] = sum[k] + std::norm(w[k]);
    const double floor = 1e-3 * sum[half + 1] / double(half) + 1e-20;
    for (size_t k = 0; k <= half; ++k) {
      const size_t a = k > 500 ? k - 500 : 0, b = std::min(half + 1, k + 501);
      const float g = float(1 / std::sqrt((sum[b] - sum[a]) / double(b - a) + floor));
      w[k] *= g;
      if (k && k < half) w[kTurnOf - k] *= g;
    }
  }
  Wave like(kTurnOf);
  for (size_t k = 0; k < kTurnOf; ++k) like[k] = std::norm(w[k]);
  turnInto(like);
  const int top = int(std::min<int64_t>(kLongest, size / 5) / 16);
  std::vector<double> v;
  for (int b = 0x20; b < top; ++b) v.push_back(like[size_t(b) * 28].real() / like[0].real());
  Wave().swap(like);
  if (v.size() < 100) return best;
  double mean = 0, wide = 0;
  for (double y : v) mean += y / double(v.size());
  for (double y : v) wide += (y - mean) * (y - mean) / double(v.size());
  wide = std::sqrt(wide) + 1e-12;
  std::vector<int> order(v.size());
  for (size_t i = 0; i < order.size(); ++i) order[i] = int(i);
  std::partial_sort(order.begin(), order.begin() + 5, order.end(), [&](int a, int b) { return v[size_t(a)] > v[size_t(b)]; });
  order.resize(5);
  for (int h : hints) if (h / 16 - 0x20 >= 0 && h / 16 - 0x20 < int(v.size())) order.push_back(h / 16 - 0x20);
  // The evened sound itself.
  for (auto& y : w) y = std::conj(y);
  turnInto(w);
  for (size_t i = 0; i < n; ++i) x[i] = w[i].real() / float(kTurnOf);
  Wave().swap(w);
  double most = 0;
  for (size_t o = 0; o < order.size(); ++o) {
    const int frames = order[o] + 0x20;  // of a piece
    const double needle = v[size_t(order[o])] / wide;
    const size_t apart = size_t(frames) * 28;
    if (needle < (o < 5 ? 10 : 5) || n < apart * 9) continue;
    const size_t m = (n - apart) / 28;
    std::vector<float> same(m), loud(m);
    for (size_t i = 0; i < m; ++i) {
      for (size_t j = i * 28; j < i * 28 + 28; ++j) same[i] += x[j] * x[j + apart], loud[i] += (x[j] * x[j] + x[j + apart] * x[j + apart]) / 2;
    }
    std::vector<float> sorted = loud;
    std::nth_element(sorted.begin(), sorted.begin() + long(m / 2), sorted.end());
    const float usual = sorted[m / 2] + 1e-12f;
    for (size_t i = 0; i < m; ++i) same[i] /= loud[i] + usual;  // (loud spots must not decide alone)
    for (int k : {2, 3}) {
      const size_t round = size_t(k * frames), rounds = m / round;
      if (rounds < 4) continue;
      std::vector<double> fold(round), sum(round * 2 + 1);
      for (size_t i = 0; i < rounds * round; ++i) fold[i % round] += same[i] / double(rounds);
      for (size_t i = 0; i < round * 2; ++i) sum[i + 1] = sum[i] + fold[i % round];
      size_t from = 0;
      for (size_t i = 1; i < round; ++i) if (sum[i + size_t(frames)] - sum[i] > sum[from + size_t(frames)] - sum[from]) from = i;
      Twin t;
      t.piece = frames * 16, t.tracks = k, t.from = int64_t(from) * 16, t.needle = needle, t.rounds = int64_t(rounds);
      t.high = (sum[from + size_t(frames)] - sum[from]) / frames;
      t.low = (sum[round] - t.high * frames) / double((k - 1) * frames);
      int yes = 0, all = 0;
      for (size_t i = from; i + round <= m; i += round, ++all) {
        double part[3] = {};
        for (size_t j = 0; j < round; ++j) part[j / size_t(frames)] += same[i + j];
        yes += part[0] > part[1] && (k == 2 || part[0] > part[2]);
      }
      t.votes = all ? double(yes) / all : 0;
      const double stands = t.high - std::abs(t.low);
      if (!best.piece || stands > most + 0.03) best = t, most = stands;
    }
  }
  return best;
}

// The sound round every join of a song, to try where exactly the pieces begin.
struct Joins {
  static constexpr int kSides = 48, kTail = 6;
  std::vector<std::vector<uint8_t>> at;

  Joins(Source& file, int64_t song, int64_t size, int piece, int64_t from) {
    const int64_t n = (size - from) / piece;
    for (int64_t i = 1; i < n && i < 500; ++i) {
      std::vector<uint8_t> d((kSides * 2 + kTail + 1) * 16);
      const int64_t a = song + from + i * piece - (kSides + kTail) * 16;
      if (a < 0 || !file.read(a, d.data(), d.size())) d.clear();
      at.push_back(std::move(d));
    }
  }
  // How rough it is from the end of a piece to the beginning of the same track's next one, everything `off` frames later.
  double rough(int off, int tracks) const {
    double sum = 0;
    int n = 0;
    for (size_t i = 0; i + size_t(tracks) - 1 < at.size(); ++i) {
      const auto &a = at[i], &b = at[i + size_t(tracks) - 1];
      if (a.empty() || b.empty()) continue;
      float out[28 * (kTail + 1)], h1 = 0, h2 = 0;
      for (int f = 0; f < kTail; ++f) psDecode(&a[size_t(kSides + off + f) * 16], out + f * 28, h1, h2);
      psDecode(&b[size_t(kSides + kTail + off) * 16], out + kTail * 28, h1, h2);
      const float* z = out + kTail * 28;
      const auto bend = [&](int j) { return std::abs(double(z[j]) - 2 * double(z[j - 1]) + double(z[j - 2])); };
      double in = 0;
      for (int j = -20; j < 0; ++j) in += bend(j) / 20;
      const double join = (bend(0) + bend(1)) / 2, small = 8;
      sum += std::clamp(std::log2((join + small) / (in + small)), -1.0, 4.0), ++n;
    }
    return n < 4 ? 9 : sum / n;
  }
};

bool soundOrSilence(Source& file, int64_t from, int64_t to) {
  std::vector<uint8_t> d(static_cast<size_t>(to - from));
  if (from < 0 || !file.read(from, d.data(), d.size())) return false;
  for (size_t i = 0; i + 16 <= d.size(); i += 16) if ((d[i] & 15) > 12 || d[i] >> 4 > 4 || d[i + 1] > 7 || d[i + 1] == 1) return false;
  return true;
}

} // namespace

namespace {

constexpr int64_t kWindow = kHeard;

int64_t apart(int64_t a, int64_t b, int64_t round) {  // (on a circle)
  const int64_t d = ((a - b) % round + round) % round;
  return std::min(d, round - d);
}

// A part of a stretch with one kind of pieces; `from` counts from the stretch's beginning.
struct Part { Twin twin; int64_t first = 0, last = 0; int windows = 1; };

// Do its pieces fit all the way through a stereo song? (Each third for itself: a second song may hang on its end.)
bool holds(Source& file, const RawSound& s) {
  const int64_t round = int64_t(s.block) * 2;
  if (s.block < 0x100 || s.size < round * 24) return true;
  for (int third = 0; third < 3; ++third) {
    const int64_t at = s.size / 3 * third / round * round, size = std::min(s.size / 3, round * 120);
    const Joins joins(file, s.offset + at, size, s.block, 0);
    const double one = joins.rough(0, 1), two = joins.rough(0, 2);
    if (one < 9 && two < 9 && one - two < 0.06) return false;
  }
  return true;
}

// How alike the two sides of every round are (between -1 and 1), rounds of `t` counted from `from`.
std::vector<double> rounds(const std::vector<float>& x, int64_t base, const Twin& t, int64_t from) {
  std::vector<double> out;
  const size_t n = size_t(t.piece) / 16 * 28;
  for (int64_t at = from; ; at += int64_t(t.piece) * t.tracks) {
    const int64_t i = (at - base) / 16 * 28;
    if (i < 0 || size_t(i) + n * 2 > x.size()) break;
    double ab = 0, aa = 1, bb = 1;
    for (size_t j = 0; j < n; ++j) {
      const double a = x[size_t(i) + j], b = x[size_t(i) + n + j];
      ab += a * b, aa += a * a, bb += b * b;
    }
    out.push_back(ab / std::sqrt(aa * bb));
  }
  return out;
}

// Where in a stretch the part after `a` begins: at the start of one of its rounds, on the file's grid, where the pieces of
// the one stop being alike and those of the other begin.
int64_t border(Source& file, const RawSound& s, const Part& a, const Part& b, int place) {
  const int64_t ra = int64_t(a.twin.piece) * a.twin.tracks, rb = int64_t(b.twin.piece) * b.twin.tracks;
  const int64_t low = std::max<int64_t>(0, a.last - kWindow / 2), high = std::min(s.size, b.first + kWindow);
  if (high <= low || high - low > 0x1000000) return -1;
  std::vector<uint8_t> data(size_t(high - low) / 16 * 16);
  if (!file.read(s.offset + low, data.data(), data.size())) return -1;
  std::vector<float> x(data.size() / 16 * 28);
  float h1 = 0, h2 = 0, before = 0;
  for (size_t i = 0; i < data.size() / 16; ++i) psDecode(&data[i * 16], &x[i * 28], h1, h2);
  for (float& y : x) { const float now = y; y = now - before, before = now; }
  const auto next = [](int64_t phase, int64_t round, int64_t at) { return at + ((phase - at) % round + round) % round; };
  const int64_t fa = next(a.twin.from, ra, low), fb = next(b.twin.from, rb, low);
  const std::vector<double> va = rounds(x, low, a.twin, fa), vb = rounds(x, low, b.twin, fb);
  if (va.size() < 3 || vb.size() < 3) return -1;
  // (Half of what is usual in its own part: a round has to be liker than that to count for it.)
  const auto half = [](std::vector<double> v) { std::sort(v.begin(), v.end()); return std::max(0.02, v[v.size() * 4 / 5] / 2); };
  const double ha = half(va), hb = half(vb);
  int64_t best = -1;
  double most = -1e9;
  for (size_t i = 0; i < vb.size(); ++i) {
    for (int q = -24; q <= 24; ++q) {
      const int64_t at = fb + int64_t(i) * rb + q * 16;
      if (at <= low || ((s.offset + at) & 0x7FF) != place) continue;
      double sum = -std::abs(q) * 0.002;
      for (size_t j = 0; j < va.size(); ++j) if (fa + int64_t(j + 1) * ra <= at + 0x800) sum += std::min(va[j], ha * 2) / ha - 1;
      for (size_t j = i; j < vb.size(); ++j) sum += std::min(vb[j], hb * 2) / hb - 1;
      if (sum > most) most = sum, best = at;
    }
  }
  return best;
}

// How alike the sides are for each of these beginnings, heard in the middle of the song.
std::vector<double> likeness(Source& file, const RawSound& s, const Twin& t, size_t n, const std::function<int64_t(size_t)>& from) {
  std::vector<double> out(n);
  const int64_t round = int64_t(t.piece) * t.tracks, at = (s.size > 0x300000 ? s.size / 2 : s.size / 4) / 16 * 16;
  std::vector<uint8_t> data(size_t(std::min<int64_t>(s.size - at, std::max<int64_t>(0x100000, round * 8)) / 16 * 16));
  if (data.empty() || !file.read(s.offset + at, data.data(), data.size())) return out;
  std::vector<float> x(data.size() / 16 * 28);
  float h1 = 0, h2 = 0, before = 0;
  for (size_t i = 0; i < data.size() / 16; ++i) psDecode(&data[i * 16], &x[i * 28], h1, h2);
  for (float& y : x) { const float now = y; y = now - before, before = now; }
  for (size_t i = 0; i < n; ++i) {
    const int64_t first = at + ((from(i) - at) % round + round) % round;
    std::vector<double> v = rounds(x, at, t, first);
    for (double y : v) out[i] += y / double(v.size());
  }
  return out;
}

// Do both sides begin here with an empty frame, and the sound behind it?
bool beginsAt(Source& file, int64_t at, const Twin& t) {
  if (at < 0) return false;
  for (int c = 0; c < t.tracks; ++c) {
    uint8_t d[64];
    if (!file.read(at + int64_t(c) * t.piece, d, sizeof d)) return false;
    if (std::any_of(d, d + 16, [](uint8_t b) { return b != 0; }) || std::all_of(d + 18, d + 64, [](uint8_t b) { return b == 0; })) return false;
  }
  return true;
}

// Are the two sides of the first round as alike as those of the rounds behind it?
bool firstAlike(Source& file, int64_t at, const Twin& t) {
  const int64_t round = int64_t(t.piece) * t.tracks;
  std::vector<uint8_t> data(size_t(std::min<int64_t>(round * 9, 0x200000) / 16 * 16));
  if (at < 0 || !file.read(at, data.data(), data.size())) return false;
  std::vector<float> x(data.size() / 16 * 28);
  float h1 = 0, h2 = 0, before = 0;
  for (size_t i = 0; i < data.size() / 16; ++i) psDecode(&data[i * 16], &x[i * 28], h1, h2);
  for (float& y : x) { const float now = y; y = now - before, before = now; }
  std::vector<double> v = rounds(x, 0, t, 0);
  if (v.size() < 4) return false;
  const double first = v[0];
  std::sort(v.begin() + 1, v.end());
  return first > 0.03 && first > v[1 + (v.size() - 1) / 2] / 2;
}

} // namespace

// Songs behind each other whose pieces line up: where, counted from the first one's beginning, does the next one begin? Both sides
// begin with an empty frame there, and the sound before it had come to its end.
std::vector<int64_t> psSeams(Source& file, const RawSound& s) {
  std::vector<int64_t> out;
  if (s.codec != 'p' || s.channels != 2 || s.block < 0x200 || s.period || s.count || s.loopStart >= 0) return out;
  Twin t;
  t.piece = s.block, t.tracks = 2;
  const int64_t round = int64_t(s.block) * 2;
  for (int64_t at = round * 3; at + round * 3 <= s.size; at += round) {
    if (!beginsAt(file, s.offset + at, t)) continue;
    bool ends = true;
    for (int c = 1; c <= 2 && ends; ++c) {
      // (The last frames of the turn in front: filled up, or with the mark of a song's end.)
      uint8_t d[64];
      if (!file.read(s.offset + at - (c - 1) * int64_t(s.block) - 64, d, sizeof d)) return out;
      bool mark = false, still = true;
      for (int i = 0; i < 4; ++i) mark = mark || d[i * 16 + 1] == 1 || d[i * 16 + 1] == 7 || d[i * 16 + 1] == 3, still = still && std::all_of(d + i * 16 + 2, d + i * 16 + 16, [&](uint8_t b) { return b == d[i * 16 + 2]; });
      ends = mark || still;
    }
    if (ends) out.push_back(at);
  }
  return out;
}

void psCut(Source& file, const std::vector<RawSound*>& sounds, std::map<const RawSound*, std::vector<RawSound>>& glued, int64_t least) {
  const auto cut = [&](const RawSound& s, std::vector<RawSound>& out) {
    std::vector<int64_t> at{0};
    if (s.size >= least) for (int64_t a : psSeams(file, s)) at.push_back(a);
    for (size_t i = 0; i < at.size(); ++i) {
      RawSound part = s;
      part.offset = s.offset + at[i], part.size = (i + 1 < at.size() ? at[i + 1] : s.size) - at[i];
      out.push_back(part);
    }
  };
  for (RawSound* s : sounds) {
    std::vector<RawSound> all;
    cut(*s, all);
    const auto behind = glued.find(s);
    if (behind != glued.end()) for (const RawSound& one : behind->second) cut(one, all);
    if (all.size() < 2) continue;
    *s = all[0];
    glued[s].assign(all.begin() + 1, all.end());
  }
}

size_t psTwins(Source& file, const std::vector<RawSound*>& sounds, const std::function<bool()>& more, std::map<const RawSound*, std::vector<RawSound>>* glued) {
  struct Song { RawSound* sound; std::vector<Part> parts; };
  struct Piece { size_t song; int64_t from, to; Twin twin; std::vector<double> rough; double stands = 0; int reach = 0; };
  std::vector<Song> songs;
  size_t none = 0, asked = 0;
  const auto turns = turnsOf(kTurnOf);
  const auto begun = std::chrono::steady_clock::now();
  const bool brief = more && !std::getenv("SOLUTION") && !std::getenv("FRESH");  // (on a phone)
  for (RawSound* s : sounds) {
    if (s->codec != 'p' || s->channels > 2 || s->period || s->skip || s->count || s->loopStart >= 0 || s->size < (brief ? 0x40000 : 0x20000)) continue;
    if (s->channels == 2 && holds(file, *s)) continue;
    if (more && !more()) return 0;
    Song song{s, {}};
    const int64_t windows = s->size < kWindow * 8 / 5 ? 1 : (s->size + kWindow - 1) / kWindow;
    for (int64_t w = 0; w < windows; ++w) {
      const int64_t at = windows == 1 ? 0 : std::min(w * kWindow, (s->size - kWindow) / 16 * 16);
      if (w && more && !more()) return 0;
      // (On a phone a very long one is heard at its beginning, in the middle and at its end when these agree.)
      if (w > 2 && w + 2 < windows && song.parts.size() < 2 && w != windows / 2 && (brief || windows > 400)) continue;
      Twin t = listen(file, s->offset + at, windows == 1 ? s->size : kWindow, {});
      if (!t.sure()) continue;
      const int64_t round = int64_t(t.piece) * t.tracks;
      t.from = (t.from + at) % round;
      const int64_t end = std::min(s->size, at + (windows == 1 ? s->size : kWindow));
      if (!song.parts.empty() && song.parts.back().twin.piece == t.piece && apart(song.parts.back().twin.from, t.from, round) <= 0x400) {
        Part& p = song.parts.back();
        p.last = end, ++p.windows;
        if (t.high - std::abs(t.low) > p.twin.high - std::abs(p.twin.low)) p.twin = t;
      } else {
        song.parts.push_back({t, at, end});
      }
    }
    none = song.parts.empty() ? none + 1 : 0, ++asked;
    songs.push_back(std::move(song));
    // (Really one track, or speech. A scan on a phone stops asking sooner than the workshop does.)
    if (none >= 24 && (brief || none == asked)) break;
    if (brief && (asked >= 150 || std::chrono::steady_clock::now() - begun > std::chrono::seconds(100))) break;
  }
  // What two songs of a file say, the quieter ones are asked for.
  std::map<int, int> pieces;
  for (const Song& s : songs) for (const Part& p : s.parts) ++pieces[p.twin.piece];
  std::vector<std::pair<int, int>> usual;
  for (const auto& [piece, n] : pieces) if (n >= 2) usual.push_back({-n, piece});
  std::sort(usual.begin(), usual.end());
  std::vector<int> hints;
  for (const auto& [n, piece] : usual) if (hints.size() < 6) hints.push_back(piece);
  for (Song& s : songs) {
    if (!s.parts.empty() || hints.empty()) continue;
    if (more && !more()) return 0;
    const Twin t = listen(file, s.sound->offset, s.sound->size, hints);
    if (t.piece && (t.sure() || (t.fits() && std::find(hints.begin(), hints.end(), t.piece) != hints.end()))) s.parts.push_back({t, 0, s.sound->size});
  }
  const auto joined = [&](Piece& p) {
    const RawSound& s = *songs[p.song].sound;
    const Joins joins(file, s.offset + p.from, p.to - p.from, p.twin.piece, ((p.twin.from - p.from) % (int64_t(p.twin.piece) * p.twin.tracks) + int64_t(p.twin.piece) * p.twin.tracks) % (int64_t(p.twin.piece) * p.twin.tracks));
    p.reach = std::min(Joins::kSides, p.twin.piece / 1024), p.rough.clear();
    for (int q = -p.reach; q <= p.reach; ++q) p.rough.push_back(joins.rough(q, p.twin.tracks));
    std::vector<double> sorted = p.rough;
    std::sort(sorted.begin(), sorted.end());
    const double middle = sorted[sorted.size() / 2];
    for (double& y : sorted) y = std::abs(y - middle);
    std::sort(sorted.begin(), sorted.end());
    const size_t low = size_t(std::min_element(p.rough.begin(), p.rough.end()) - p.rough.begin());
    p.stands = (middle - p.rough[low]) / (sorted[sorted.size() / 2] * 1.5 + 0.01);
    return int64_t(low) - p.reach;
  };
  // The songs of a file all begin at the same place of a sector.
  std::map<int, int> grid;
  std::vector<Piece> all;
  for (size_t i = 0; i < songs.size(); ++i) {
    if (songs[i].parts.size() != 1) continue;
    Piece p{i, 0, songs[i].sound->size, songs[i].parts[0].twin, {}};
    const int64_t low = joined(p);
    if (p.stands >= 3.5 && p.twin.high >= 0.1) ++grid[int((songs[i].sound->offset + p.twin.from + low * 16) & 0x7FF)];
    all.push_back(std::move(p));
  }
  int place = 0, most = 1;
  for (const auto& [at, n] : grid) if (n > most) place = at, most = n;
  // Long stretches with several kinds of pieces are several songs.
  for (size_t i = 0; i < songs.size(); ++i) {
    std::vector<Part>& parts = songs[i].parts;
    if (parts.size() < 2) continue;
    const RawSound& s = *songs[i].sound;
    int64_t from = 0;
    size_t current = 0;
    for (size_t k = 1; k <= parts.size(); ++k) {
      int64_t to = s.size;
      if (k < parts.size()) {
        to = glued ? border(file, s, parts[current], parts[k], place) : -1;
        if (to <= from) continue;  // (not found: what is heard longer keeps the whole)
      }
      Piece p{i, from, to, parts[current].twin, {}};
      joined(p);
      all.push_back(std::move(p));
      from = to, current = k;
    }
  }
  size_t changed = 0;
  std::map<size_t, std::vector<std::pair<bool, RawSound>>> now;
  std::vector<std::pair<int64_t, int64_t>> taken;
  for (const RawSound* o : sounds) taken.push_back({o->offset, o->offset + o->size});
  std::map<size_t, RawSound> before;
  for (Piece& p : all) before.try_emplace(p.song, *songs[p.song].sound);
  for (Piece& p : all) {
    const Twin& t = p.twin;
    RawSound s = before[p.song];
    s.offset += p.from, s.size = p.to - p.from;
    const int64_t round = int64_t(t.piece) * t.tracks;
    const int64_t estimate = ((t.from - p.from) % round + round) % round;
    int best = 0;
    double low = 99;
    bool on = false;
    for (int q = -p.reach; q <= p.reach; ++q) if (p.rough[size_t(q + p.reach)] < low) best = q, low = p.rough[size_t(q + p.reach)];
    const int smooth = best;
    // Places where it may begin, the likeliest first. Encoders begin each side with an empty frame: where both do, and not in the
    // middle of silence; where the song was found, if it had these pieces; the place in a sector where most songs of the file
    // begin; where the joins are smoothest.
    struct Start { int64_t from; const char* sign; };
    std::vector<Start> starts;
    const auto& was = before[p.song];
    if (!p.from) {
      int64_t there = -1;
      for (int q = -p.reach; q <= p.reach; ++q) {
        for (const int64_t c : {(estimate + q * 16 + round) % round, (estimate + q * 16 + round) % round - round}) {
          if (c >= -0x800 && c < round && p.rough[size_t(q + p.reach)] < low + 0.25 && beginsAt(file, s.offset + c, t)) there = there == -1 || there == c ? c : -2;
        }
      }
      if (there != -1 && there != -2) starts.push_back({there, " (empty frames)"});
      if (was.channels == 2 && was.block == t.piece && t.tracks == 2) starts.push_back({0, " (as listed)"});
    }
    double sector = 99;
    for (int q = -p.reach; q <= p.reach; ++q) {
      const double y = p.rough[size_t(q + p.reach)];
      if (((s.offset + estimate + q * 16) & 0x7FF) == place && y < low + 0.06 && y < sector) sector = y, on = true;
      if (on && y == sector && ((s.offset + estimate + q * 16) & 0x7FF) == place) best = q;
    }
    if (on) starts.push_back({(estimate + best * 16 + round) % round, " (grid)"});
    starts.push_back({(estimate + smooth * 16 + round) % round, ""});
    // Asked further on in the song: cut rightly, the two sides are the most alike.
    const std::vector<double> alike = likeness(file, s, t, starts.size(), [&](size_t i) { return starts[i].from; });
    size_t chosen = 0;
    for (size_t i = 1; i < starts.size(); ++i) if (alike[i] > alike[chosen] + 0.003) chosen = i;
    int64_t from = starts[chosen].from;
    const std::string sign = starts[chosen].sign;
    low = Joins(file, s.offset, s.size, t.piece, (from + round) % round).rough(0, t.tracks);
    // The sound has to break where one track's piece ends and the other's begins.
    const Joins joins(file, s.offset, s.size, t.piece, from);
    const double one = joins.rough(0, 1);
    const bool breaks = one - low >= 0.04 || (t.needle >= 40 && t.high >= 0.15 && t.votes >= 0.9 && t.rounds >= 8);
    const int64_t end = s.offset + s.size;
    // (A song found in the middle of its first round begins before the first sound heard.)
    // Another song may seem to end in there: by less than a sector that is this one's own beginning, else the round has to be
    // as alike as the ones behind it.
    if (from > 0 && from + 0x10 < round && !p.from && sign != " (empty frames)" && sign != " (as listed)") {
      const int64_t front = s.offset + from - round;
      int64_t over = 0;
      for (const auto& [a, b] : taken) if (a < s.offset && b > front) over = std::max(over, a < front ? b - front : round);
      if (front >= 0 && soundOrSilence(file, front, s.offset) && (over <= 0x800 || firstAlike(file, front, t))) from -= round;
    }
    if (std::getenv("PSSAY")) {
      std::fprintf(stderr, "TWINS %llx: pieces of %x, %d tracks, from %llx%s, likeness %.3f / %.3f, votes %.2f, needle %.0f, %lld rounds, join %.1f, %.2f against %.2f%s%s\n", static_cast<unsigned long long>(s.offset), unsigned(t.piece), t.tracks,
                   static_cast<long long>(from), sign.c_str(), t.high, t.low, t.votes, t.needle, static_cast<long long>(t.rounds), p.stands, low, one, breaks ? "" : " NO BREAK", p.from ? " SECOND" : "");
    }
    if (!breaks || end - s.offset - from < round * 3) {
      now[p.song].push_back({false, s});
      continue;
    }
    s.offset += from, s.size = end - s.offset;
    if (s.size % round < round - t.piece) s.size -= s.size % round;
    s.channels = 2, s.block = t.piece;
    if (t.tracks == 3) s.codec = 'x', s.period = 3, s.skip = 0, s.beside = "lrc";
    now[p.song].push_back({true, s});
  }
  for (auto& [song, list] : now) {
    if (std::none_of(list.begin(), list.end(), [](const auto& p) { return p.first; })) continue;
    ++changed;
    *songs[song].sound = list[0].second;
    for (size_t i = 1; i < list.size(); ++i) (*glued)[songs[song].sound].push_back(list[i].second);
  }
  if (changed) {
    // (Where a song now begins in the last bytes of the one before, that one ends there.)
    std::vector<RawSound*> row(sounds.begin(), sounds.end());
    if (glued) for (auto& [s, list] : *glued) for (RawSound& one : list) row.push_back(&one);
    std::sort(row.begin(), row.end(), [](const RawSound* a, const RawSound* b) { return a->offset < b->offset; });
    for (size_t i = 0; i + 1 < row.size(); ++i) {
      RawSound &a = *row[i];
      const int64_t next = row[i + 1]->offset, round = int64_t(a.block) * (a.codec == 'x' ? a.period : a.channels);
      if (next <= a.offset || a.offset + a.size <= next || a.count || a.loopStart >= 0 || a.codec == 'r' || (a.codec == 'p' && a.period)) continue;
      a.size = next - a.offset;
      if (round > 0 && a.size > round && a.size % round < round - a.block) a.size -= a.size % round;
    }
  }
  return changed;
}

} // namespace gamemusic
