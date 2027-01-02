#include "psadpcm.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cmath>
#include <complex>
#include <cstring>
#include <map>

namespace gamemusic {

namespace {

constexpr float kF1[5] = {0, 0.9375f, 1.796875f, 1.53125f, 1.90625f};
constexpr float kF2[5] = {0, 0, -0.8125f, -0.859375f, -0.9375f};

bool allZero(const uint8_t* p, size_t n) {
  for (size_t i = 0; i < n; ++i) if (p[i]) return false;
  return true;
}

} // namespace

void psDecode(const uint8_t* frame, float* out, float& h1, float& h2) {
  const int filter = std::min(frame[0] >> 4, 4), shift = std::min(frame[0] & 15, 12);
  const float f1 = kF1[filter], f2 = kF2[filter], scale = float(1 << (12 - shift));
  // An end mark carries no sound.
  if (frame[1] == 7) {
    std::fill(out, out + 28, 0.0f);
    h1 = h2 = 0;
    return;
  }
  for (int i = 0; i < 28; ++i) {
    const uint8_t byte = frame[2 + i / 2];
    int nibble = i & 1 ? byte >> 4 : byte & 15;
    if (nibble > 7) nibble -= 16;
    const float x = std::clamp(float(nibble) * scale + f1 * h1 + f2 * h2, -32768.0f, 32767.0f);
    out[i] = x;
    h2 = h1;
    h1 = x;
  }
}

int psSector(const uint8_t* s) {
  int sound = 0, zeros = 0, wide = 0;
  for (int f = 0; f < 128; ++f) {
    const uint8_t* p = s + f * 16;
    if (!PsFrame::valid(p)) return 0;
    if (allZero(p, 16)) continue;
    // (The end mark 00 07 77 77 … and frames of silence with a header byte are neither sound nor a reason against it.)
    ++sound;
    for (int i = 2; i < 16; ++i) zeros += p[i] == 0, wide += (p[i] & 0x0F) >= 2 && (p[i] & 0x0F) <= 14 && (p[i] >> 4) >= 2 && (p[i] >> 4) <= 14;
  }
  if (sound == 0) return 2;
  // Lists of small numbers also pass the frame test: there most bytes are 0, in sound nearly none are.
  if (zeros * 4 > sound * 14) return sound < 8 ? 2 : 0;
  return wide * 5 > sound * 14 ? 1 : sound < 8 ? 2 : 0;
}

void PsFinder::close() {
  if (start_ >= 0 && last_ - start_ >= least_) found.push_back({start_, last_});
  start_ = -1;
  endMark_ = false;
}

void PsFinder::feed(int64_t at, const uint8_t* data, size_t size) {
  constexpr int kSector = 0x800;
  if (at != next_) close(), tail_.clear();
  next_ = at + int64_t(size);
  // (A sound off the sectors is read across their borders, the first one from the sector before it.)
  std::vector<uint8_t> joined(tail_);
  joined.insert(joined.end(), data, data + size);
  const uint8_t* base = joined.data() + tail_.size();
  const int before = int(tail_.size());
  for (int64_t in = 0; in + kSector <= int64_t(size); in += kSector) {
    const uint8_t* s = base + in;
    const int64_t here = at + in;
    if (start_ < 0) shift_ = 0;
    const bool room = in + kSector + shift_ <= int64_t(size);
    int kind = psSector(room ? s + shift_ : s - (before ? 16 - shift_ : 0));
    if (start_ < 0 && kind == 0 && in + kSector + 16 <= int64_t(size)) {
      // Inside an archive it may lie 4, 8 or 12 bytes off.
      for (int shift : {4, 8, 12}) {
        if (psSector(s + shift) != 1) continue;
        kind = 1, shift_ = shift;
        break;
      }
    }
    if (kind == 0) {
      close();
      continue;
    }
    if (kind == 2) {
      // Silence: part of it when it goes on after a short while.
      if (start_ >= 0 && here - last_ > (64 << 10)) close();
      continue;
    }
    s += room ? shift_ : 0;
    // A new sound begins with a frame of zeros right after an end mark.
    if (start_ >= 0 && (endMark_ || here > last_) && allZero(s + 2, 14) && s[0] <= 12) close();
    if (start_ < 0) {
      start_ = here + shift_;
      // Its first frames are in the sector before, behind a header.
      for (int back = 1; back <= kSector / 16 && in + before + shift_ - back * 16 >= 0; ++back) {
        const uint8_t* f = s - back * 16;
        if (!PsFrame::valid(f) || f[1] == 1 || f[1] == 7) break;
        const int64_t from = here + shift_ - back * 16;
        if (allZero(f, 16)) {
          // The frame of zeros many sounds begin with, or the filling behind a header: the rounder place of the two.
          if ((from & -from) >= (start_ & -start_)) start_ = from;
          break;
        }
        start_ = from;
      }
    }
    last_ = here + kSector + shift_;
    endMark_ = false;
    for (int f = 0; f < 128; ++f) if (s[f * 16 + 1] == 1 || s[f * 16 + 1] == 7) endMark_ = true;
  }
  if (size >= size_t(kSector)) tail_.assign(data + size - kSector, data + size);
}

std::vector<PsStretch> psStretches(Source& file, int64_t least, const std::function<bool(int64_t bytes)>& more, int64_t from, int64_t to) {
  constexpr size_t kBlock = 4 << 20;
  PsFinder finder(least);
  std::vector<uint8_t> block(kBlock);
  if (to < 0 || to > file.size()) to = file.size();
  for (int64_t at = from; at + 0x800 <= to; at += int64_t(kBlock)) {
    if (more && !more(at)) return finder.found;
    const size_t take = size_t(std::min<int64_t>(int64_t(kBlock), to - at)) & ~size_t(0x7FF);
    if (file.read(at, block.data(), take)) finder.feed(at, block.data(), take);
  }
  finder.close();
  return finder.found;
}

namespace {

constexpr double kPi = 3.14159265358979;

// Fourier transform in place; its size is a power of two.
void transform(std::vector<std::complex<float>>& f) {
  const size_t size = f.size();
  static thread_local std::vector<std::complex<float>> turns;
  if (turns.size() != size / 2) {
    turns.resize(size / 2);
    for (size_t i = 0; i < turns.size(); ++i) turns[i] = std::complex<float>(float(std::cos(-2 * kPi * double(i) / double(size))), float(std::sin(-2 * kPi * double(i) / double(size))));
  }
  for (size_t i = 1, j = 0; i < size; ++i) {
    size_t bit = size >> 1;
    for (; j & bit; bit >>= 1) j ^= bit;
    j ^= bit;
    if (i < j) std::swap(f[i], f[j]);
  }
  for (size_t n = 2; n <= size; n <<= 1) {
    const size_t half = n / 2, step = size / n;
    for (size_t i = 0; i < size; i += n) {
      for (size_t k = 0; k < half; ++k) {
        const auto u = f[i + k], v = f[i + k + half] * turns[k * step];
        f[i + k] = u + v, f[i + k + half] = u - v;
      }
    }
  }
}

double alike(const float* a, const float* b, int n) {
  double ab = 0, aa = 1, bb = 1;
  for (int i = 0; i < n; ++i) ab += double(a[i]) * b[i], aa += double(a[i]) * a[i], bb += double(b[i]) * b[i];
  return ab / std::sqrt(aa * bb);
}

void steps(std::vector<float>& x) {
  float last = 0;
  for (float& v : x) {
    const float now = v;
    v = now - last;
    last = now;
  }
}

// Blocks of whole sectors that the sound does not quite fill: every one begins or ends with the same bit of nothing.
void psFilling(Source& file, const PsStretch& stretch, PsWeave& way) {
  way.pad = way.lead = 0;
  
  if (way.block < 0x800) return;
  const int frames = way.block / 16, many = int(std::min<int64_t>((stretch.end - stretch.start) / way.block, 24));
  if (many < 4) return;
  std::vector<uint8_t> data(size_t(many) * size_t(way.block));
  if (!file.read(stretch.start, data.data(), data.size())) return;
  auto empty = [&](int64_t frame) { return allZero(data.data() + frame * 16, 16); };
  if (way.skip) {
    // Where a block begins was only heard roughly. A loop mark or the last sound before nothing says it to the frame.
    const int near = way.skip / 16;
    int best = near, most = 0;
    for (int at = std::max(1, near - 64); at <= near + 64; ++at) {
      int said = 0;
      for (int64_t f = at; f < int64_t(many) * frames; f += frames) said += !empty(f - 1) && (empty(f) || data[size_t(f - 1) * 16 + 1] == 3 || data[size_t(f - 1) * 16 + 1] == 1);
      if (said > most) best = at, most = said;
    }
    if (most * 2 > many) way.skip = best * 16;
  }
  int tail = frames, lead = frames, counted = 0;
  for (int64_t at = way.skip / 16; at + frames <= int64_t(many) * frames; at += frames) {
    int last = 0, first = 0;
    while (last < frames && empty(at + frames - 1 - last)) ++last;
    if (last == frames) continue;
    while (empty(at + first)) ++first;
    tail = std::min(tail, last), lead = std::min(lead, first), ++counted;
  }
  if (counted < 3) return;
  if (tail >= 2 && !way.skip) way.pad = tail * 16;
  else if (lead >= 2) way.lead = lead * 16;
}

// One place of a sound, read as if it had one channel (right again a few frames after each change of channel).
struct Place {
  int64_t base = 0;  // its first frame, counted from where the sound begins
  int frames = 0;
  std::vector<uint8_t> data;
  std::vector<float> wave;  // steps from sample to sample
  std::vector<float> loud;  // of each frame, its slow part taken out
};

} // namespace

// Left and right play the same moment: one block on, the sound matches its partner's, and one block after that it does
// not (a later moment). Compared are the steps from sample to sample (for short blocks the steps of the steps), so
// that a deep bass does not make everything look alike, and, for sides that share little, how the loudness moves. The
// size of the blocks can be any: the sound is laid over itself at every distance, and the distances at which it fits
// best are then looked at closely. A quiet opening says little: four places of the sound are heard.
std::vector<PsWeave> psWeaves(Source& file, const PsStretch& stretch, const std::vector<int>& only) {
  constexpr int kPlaces = 4, kWindow = 384 * 128, kPiece = 64, kFarthest = 12288;  // in frames
  const int64_t length = (stretch.end - stretch.start) / 16;
  if (length < 1024) return {};
  std::vector<Place> places(length > kWindow * 2 ? (only.empty() ? kPlaces : 2) : 1);
  for (size_t p = 0; p < places.size(); ++p) {
    Place& place = places[p];
    place.base = places.size() == 1 ? 0 : (length - kWindow) * int64_t(p) / int64_t(places.size()) + (only.empty() ? 0 : length / 8);
    place.frames = int(std::min<int64_t>(kWindow, length - place.base));
    place.data.resize(size_t(place.frames) * 16);
    if (!file.read(stretch.start + place.base * 16, place.data.data(), place.data.size())) return {};
    place.wave.resize(size_t(place.frames) * 28), place.loud.resize(size_t(place.frames));
    float h1 = 0, h2 = 0;
    for (int k = 0; k < place.frames; ++k) {
      const uint8_t* f = place.data.data() + size_t(k) * 16;
      psDecode(f, place.wave.data() + size_t(k) * 28, h1, h2);
      int sum = 1;
      for (int i = 2; i < 16; ++i) {
        const int a = int8_t(f[i] << 4) >> 4, b = int8_t(f[i]) >> 4;
        sum += a * a + b * b;
      }
      place.loud[size_t(k)] = float(0.5 * std::log2(double(sum)) + 12 - std::min(f[0] & 15, 12));
    }
    steps(place.wave);
    for (int s = 0; s + kPiece <= place.frames; s += kPiece) {
      double mean = 0;
      for (int i = 0; i < kPiece; ++i) mean += place.loud[size_t(s + i)];
      for (int i = 0; i < kPiece; ++i) place.loud[size_t(s + i)] -= float(mean / kPiece);
    }
  }

  // The sizes worth a closer look, in frames.
  std::vector<int> sizes;
  auto add = [&](int m) { if (m >= 128 && m <= kFarthest && std::find(sizes.begin(), sizes.end(), m) == sizes.end()) sizes.push_back(m); };
  if (only.empty()) {
    for (int m = 128; m <= 8192; m *= 2) add(m);
    for (int way = 0; way < 2; ++way) {
      // Laid over itself: the waves themselves, then the movement of the loudness.
      const int per = way ? 1 : 28, farthest = kFarthest * per;
      size_t size = 1 << 20;
      while (way && size > size_t(farthest) * 4) size /= 2;
      std::vector<std::complex<float>> f(size);
      std::vector<float> all(size, 0.0f);
      for (const Place& place : places) {
        const auto& x = way ? place.loud : place.wave;
        const size_t many = std::min(x.size(), size - size_t(farthest));
        for (size_t i = 0; i < size; ++i) f[i] = i < many ? x[i] : 0.0f;
        transform(f);
        double mean = 0;
        for (const auto& c : f) mean += std::norm(c);
        const float floor = float(std::sqrt(mean / double(size)) * 0.05 + 1e-6);
        for (size_t i = 0; i < size; ++i) {
          const float power = std::norm(f[i]);
          all[i] += power / (std::sqrt(power) + floor);
        }
      }
      for (size_t i = 0; i < size; ++i) f[i] = all[i];
      transform(f);
      // (The change of channel lies on a frame.)
      std::vector<std::pair<float, int>> peaks;
      std::vector<float> usual;
      for (int m = 16; m <= kFarthest && int64_t(m) * 3 <= places[0].frames; ++m) {
        const float v = f[size_t(m) * size_t(per)].real();
        peaks.push_back({v, m}), usual.push_back(std::fabs(v));
      }
      if (usual.size() < 64) continue;
      std::nth_element(usual.begin(), usual.begin() + int64_t(usual.size() / 2), usual.end());
      const float least = usual[usual.size() / 2] * 8;
      std::partial_sort(peaks.begin(), peaks.begin() + 8, peaks.end(), [](const auto& x, const auto& y) { return x.first > y.first; });
      for (int i = 0; i < 8; ++i) if (peaks[size_t(i)].first > least) add(peaks[size_t(i)].second);
    }
  } else {
    for (int bytes : only) add(bytes / 16);
  }

  std::vector<PsWeave> found;
  for (int m : sizes) {
    const int round = m * 2, bins = (round + kPiece - 1) / kPiece;
    std::vector<double> sums[2] = {std::vector<double>(size_t(bins)), std::vector<double>(size_t(bins))};
    std::vector<int> parts(static_cast<size_t>(bins));
    for (const Place& place : places) {
      for (int s = 0; s + kPiece + m <= place.frames; s += kPiece) {
        const int in = int((place.base + s) % round);
        // (A piece across two blocks says nothing.)
        if (in % m + kPiece > m) continue;
        const size_t a = size_t(s), b = size_t(s + m), bin = size_t(in / kPiece);
        sums[0][bin] += alike(place.wave.data() + a * 28 + 224, place.wave.data() + b * 28 + 224, kPiece * 28 - 224);
        sums[1][bin] += alike(place.loud.data() + a, place.loud.data() + b, kPiece);
        ++parts[bin];
      }
    }
    PsWeave best{2, m * 16, -1, 0, 0};
    for (int row = 0; row < 2; ++row) {
      for (int phase = 0; phase < bins; ++phase) {
        // (A sound begins at a block: only the first phase is free of doubt, the others need to be clearly better.)
        double high = 0, low = 0;
        int highs = 0, lows = 0;
        for (int s = 0; s < bins; ++s) {
          if (!parts[size_t(s)]) continue;
          const double v = sums[row][size_t(s)] / parts[size_t(s)];
          if ((s - phase + bins) % bins * kPiece < m) high += v, ++highs;
          else low += v, ++lows;
        }
        if (!highs || !lows) continue;
        const double contrast = (high / highs - std::max(0.0, low / lows)) * (row ? 0.8 : 1) - (phase ? 0.03 : 0);
        if (contrast > best.sure) best.sure = contrast, best.skip = phase * kPiece * 16;
      }
    }
    if (best.sure > 0) found.push_back(best);
  }

  // Short blocks: each side is read for itself, and compared with the same moment and one block later.
  for (int m = 1; m < 128; m *= 2) {
    if (!only.empty() && std::find(only.begin(), only.end(), m * 16) == only.end()) continue;
    PsWeave best{2, m * 16, 0, 0, 0};
    // (One whole block late: the right side would be paired with the left of the next moment.)
    for (int phase = 0; phase < m * 2; phase += phase % m == std::min(m, 8) - 1 ? m - phase % m : 1) {
      double same = 0, later = 0;
      int parts = 0;
      for (const Place& place : places) {
        const int64_t in = ((place.base - phase) % (m * 2) + m * 2) % (m * 2), from = in ? m * 2 - in : 0;
        // (Looking for the first frame: a few seconds say enough.)
        const int many = int(std::min<int64_t>(place.frames - from, m > 1 ? 4096 : 12288)) / (m * 2);
        std::vector<float> side[2];
        for (int c = 0; c < 2; ++c) {
          float g1 = 0, g2 = 0;
          side[c].resize(size_t(many) * size_t(m) * 28);
          for (int b = 0; b < many; ++b) {
            for (int k = 0; k < m; ++k) psDecode(place.data.data() + size_t(from + (b * 2 + c) * m + k) * 16, side[c].data() + size_t(b * m + k) * 28, g1, g2);
          }
          steps(side[c]), steps(side[c]);
        }
        const int all = int(side[0].size()), step = 4096, shift = m * 28;
        for (int at = 448; at + step + shift <= all; at += step) {
          same += alike(side[0].data() + at, side[1].data() + at, step);
          later += std::max(0.0, std::max(alike(side[0].data() + at + shift, side[1].data() + at, step), alike(side[0].data() + at, side[1].data() + at + shift, step)));
          ++parts;
        }
      }
      const double sure = parts ? (same - later) / parts - (phase ? 0.02 : 0) : 0;
      if (sure > best.sure) best.sure = sure, best.skip = phase * 16;
    }
    if (best.sure > 0) found.push_back(best);
  }
  std::sort(found.begin(), found.end(), [](const PsWeave& a, const PsWeave& b) { return a.sure > b.sure; });

  for (size_t i = 0; i < found.size() && i < 2; ++i) psFilling(file, stretch, found[i]);
  return found;
}

std::vector<float> psUnweave(const uint8_t* data, size_t size, const PsWeave& weave, int channel) {
  std::vector<float> out;
  const int channels = std::max(1, weave.channels);
  const size_t whole = channels == 1 ? size & ~size_t(15) : size_t(weave.block), block = whole - size_t(weave.pad);
  if (!block || weave.pad >= int(whole)) return out;
  out.reserve(size / size_t(channels) / 16 * 28 + 28);
  float h1 = 0, h2 = 0, x[28];
  for (size_t at = whole * size_t(channel) + size_t(weave.skip); at + block <= size; at += whole * size_t(channels)) {
    for (size_t f = 0; f + 16 <= block; f += 16) {
      psDecode(data + at + f, x, h1, h2);
      out.insert(out.end(), x, x + 28);
    }
  }
  return out;
}

namespace {

// How far the notes of a piece of music lie from the scale with A at 440 Hz when it is played at `rate`: a vector whose
// angle is the distance (a full turn = a semitone) and whose length, 0 to 1, says how well the notes agree.
std::pair<double, double> tuning(const std::vector<float>& x, double rate) {
  constexpr int kSize = 1 << 14;
  std::vector<float> window(kSize);
  for (int i = 0; i < kSize; ++i) window[size_t(i)] = float(0.5 - 0.5 * std::cos(2 * 3.14159265358979 * i / kSize));
  std::vector<std::complex<float>> f(kSize);
  std::vector<float> level(kSize / 2), sorted;
  const int low = int(150 * kSize / rate), high = int(1800 * kSize / rate);
  double re = 0, im = 0, all = 0;
  const int64_t last = int64_t(x.size()) - kSize, step = std::max<int64_t>(kSize / 2, last / 40);
  for (int64_t at = 0; at < last; at += step) {
    for (int i = 0; i < kSize; ++i) f[size_t(i)] = x[size_t(at + i)] * window[size_t(i)];
    transform(f);
    for (int i = 0; i < kSize / 2; ++i) level[size_t(i)] = std::abs(f[size_t(i)]) + 1e-6f;
    sorted.assign(level.begin() + low, level.begin() + high);
    std::nth_element(sorted.begin(), sorted.begin() + int64_t(sorted.size() / 2), sorted.end());
    const float floor = sorted[sorted.size() / 2] * 10;
    for (int k = low; k < high; ++k) {
      const float l = level[size_t(k)];
      if (l <= floor || l <= level[size_t(k - 1)] || l < level[size_t(k + 1)]) continue;
      const double a = std::log(level[size_t(k - 1)]), b = std::log(l), c = std::log(level[size_t(k + 1)]);
      const double note = 12 * std::log2((k + 0.5 * (a - c) / (a - 2 * b + c)) * rate / kSize / 440), weight = std::sqrt(l);
      re += weight * std::cos(2 * 3.14159265358979 * note), im += weight * std::sin(2 * 3.14159265358979 * note), all += weight;
    }
  }
  return all > 0 ? std::make_pair(re / all, im / all) : std::make_pair(0.0, 0.0);
}

} // namespace

std::pair<double, double> heardTuning(const std::vector<float>& x, double rate) { return tuning(x, rate); }

namespace {

// How roughly a song in turns of `turn` bytes goes on from a turn to the one `ways` turns later, for 1 to 16 (log2 of the bend
// at the join over the bend elsewhere: near 0 where the sound really goes on there, 9 where it can't be told). Of the turns only
// the joins are read. rough[1]: with each turn's first 16 bytes left out. From kSided on: 1 to 5 tracks that are stereo themselves,
// their turns two pieces left and two right (left, right, left, right of `turn` bytes): the sound goes on two pieces later, then
// in the track's next turn.
constexpr int kSided = 17;
bool psJoins(Source& file, int64_t at, int64_t size, int turn, std::vector<double> (&rough)[2]) {
  const int64_t all = size / turn, many = std::min<int64_t>(all, 800), first = (all - many) / 2;
  rough[0].assign(kSided + 6, 9), rough[1].assign(kSided + 6, 9);
  if (turn < 512 || turn % 16 || many < 14) return false;
  constexpr int kBefore = 384;
  struct Join { float a = 0, b = 0, usual = 0; uint8_t next[32]; };
  std::vector<Join> joins(static_cast<size_t>(many));  // the end of turn t, the beginning of turn t
  std::vector<uint8_t> data(kBefore + 32);
  float x[28];
  for (int64_t t = -1; t < many; ++t) {
    // (What stands at the end of turn t and the beginning of the next.)
    const int64_t from = at + (first + t + 1) * turn - kBefore;
    const bool before = t >= 0, after = t + 1 < many;
    const int64_t begin = before ? from : from + kBefore;
    const size_t skip = before ? 0 : kBefore, length = size_t(after ? kBefore + 32 : kBefore) - skip;
    if (!file.read(begin, data.data() + skip, length)) return false;
    if (after) std::memcpy(joins[size_t(t + 1)].next, data.data() + kBefore, 32);
    if (!before) continue;
    Join& j = joins[size_t(t)];
    float h1 = 0, h2 = 0, p = 0, q = 0;
    double bend = 0;
    for (int f = 0; f < kBefore / 16; ++f) {
      psDecode(data.data() + f * 16, x, h1, h2);
      for (const float v : x) {
        if (f >= kBefore / 32) bend += std::abs(v - 2 * p + q);
        q = p, p = v;
      }
    }
    j.a = h1, j.b = h2, j.usual = float(bend / (kBefore / 32 * 28));
  }
  for (int lead = 0; lead < 2; ++lead) {
    for (int way = 1; way < kSided + 6; ++way) {
      double sum = 0;
      int n = 0;
      for (int64_t t = 0; t < many; ++t) {
        const int64_t ways = way < kSided ? way : way == kSided ? many : (first + t) % 4 < 2 ? 2 : (way - kSided) * 4 - 2;
        if (t + ways >= many) continue;
        const Join& j = joins[size_t(t)];
        if (j.usual < 2) continue;
        float h1 = j.a, h2 = j.b, p = j.a, q = j.b;
        psDecode(joins[size_t(t + ways)].next + lead * 16, x, h1, h2);
        double bend = 0;
        for (int i = 0; i < 6; ++i) bend += std::abs(x[i] - 2 * p + q), q = p, p = x[i];
        sum += std::log2((bend / 6 + 1) / (j.usual + 1)), ++n;
      }
      if (n > 8) rough[lead][size_t(way)] = sum / n;
    }
  }
  return true;
}

// The tracks of a song woven from several, each for itself: about `seconds` from its middle.
std::vector<std::vector<float>> psTracks(Source& file, const RawSound& s, int tracks, int lead, int seconds) {
  const int64_t round = int64_t(s.block) * tracks, rounds = std::min<int64_t>(s.size / round, std::max<int64_t>(2, int64_t(seconds) * 44100 / 28 * 16 / s.block));
  std::vector<uint8_t> data(static_cast<size_t>(rounds * round));
  std::vector<std::vector<float>> out;
  if (rounds < 1 || !file.read(s.offset + (s.size / round - rounds) / 2 * round, data.data(), data.size())) return out;
  for (int c = 0; c < tracks; ++c) {
    std::vector<float> x;
    x.reserve(data.size() / size_t(tracks) / 16 * 28);
    float h1 = 0, h2 = 0, pcm[28];
    for (int64_t r = 0; r < rounds; ++r) {
      for (int at = lead; at + 16 <= s.block; at += at % kPsPiece == kPsPiece - 16 ? 16 + lead : 16) psDecode(data.data() + r * round + int64_t(c) * s.block + at, pcm, h1, h2), x.insert(x.end(), pcm, pcm + 28);
    }
    out.push_back(std::move(x));
  }
  return out;
}

// How alike two tracks go louder and softer, each part of the sound for itself (1: the two sides of one thing).
std::vector<std::vector<double>> psRhythm(const std::vector<std::vector<float>>& tracks) {
  constexpr int kSize = 4096, kBands = 32;
  std::vector<std::vector<double>> level(tracks.size());
  std::vector<std::complex<float>> f(kSize);
  for (size_t c = 0; c < tracks.size(); ++c) {
    const size_t steps = tracks[c].size() / kSize;
    std::vector<double> mean(kBands);
    for (size_t s = 0; s < steps; ++s) {
      for (int i = 0; i < kSize; ++i) f[size_t(i)] = tracks[c][s * kSize + size_t(i)] * float(0.5 - 0.5 * std::cos(2 * kPi * i / kSize));
      transform(f);
      int from = 3;
      for (int b = 0; b < kBands; ++b) {
        const int to = std::max(from + 1, int(4 * std::pow(375.0, double(b + 1) / kBands)));
        double sum = 0;
        for (int i = from; i < to; ++i) sum += std::abs(f[size_t(i)]);
        level[c].push_back(std::log(sum / (to - from) + 100)), mean[size_t(b)] += level[c].back() / double(steps), from = to;
      }
    }
    double length = 1e-9;
    for (size_t i = 0; i < level[c].size(); ++i) level[c][i] -= mean[i % kBands], length += level[c][i] * level[c][i];
    for (double& v : level[c]) v /= std::sqrt(length);
  }
  std::vector<std::vector<double>> same(tracks.size(), std::vector<double>(tracks.size()));
  for (size_t a = 0; a < tracks.size(); ++a) {
    for (size_t b = 0; b < tracks.size(); ++b) for (size_t i = 0; i < level[a].size() && i < level[b].size(); ++i) same[a][b] += level[a][i] * level[b][i];
  }
  return same;
}

// Of how many tracks the headless songs of a file are woven, heard at the joins (see psJoins), and whether 16 bytes of something
// else stand in front of each turn. What one song says softly counts when several others say it clearly.
class PsCounter {
public:
  explicit PsCounter(Source& file) : file_(file) {}

  void add(RawSound* sound, const std::vector<int>& turns) {
    const RawSound& s = *sound;
    if (s.period || s.skip || (s.channels != 1 && s.channels != 2)) return;
    Song song{sound};
    if (s.channels == 1) {
      // (One track goes on smoothly wherever it is cut.)
      for (int turn : turns) {
        if (turn < 2048 || s.size < int64_t(turn) * 40) continue;
        const Look c = look(s, turn);
        const double one = c.v.empty() ? 9 : c.v[1];
        if (one > 8 || one < 0.45 || c.tracks < 2 || c.low > one - 0.45 || (c.tracks > 2 && !c.clear)) continue;
        song.own = c;
        break;
      }
      if (!song.own.tracks) return;
    } else {
      if (s.block < 1024) return;
      song.own = look(s, s.block);
      // (Nothing stands out: the turns may be longer or shorter than they seemed. What only holds at another size has to be clear.)
      if (!song.own.tracks && !song.own.sided) {
        for (int turn : {s.block * 2, s.block * 4, s.block / 2, s.block / 4}) {
          if (turn < 2048 || turn > 262144 || turn % 16 || s.size < int64_t(turn) * 60) continue;
          if (song.own.lead && turn < s.block) break;  // (bytes in front of the turns: there they do begin)
          const Look c = look(s, turn);
          if (!c.sided && (c.tracks < 2 || c.stands < 5.5 || (c.tracks > 2 && !c.clear))) continue;
          song.own = c;
          break;
        }
      }
    }
    songs_.push_back(std::move(song));
  }

  void finish() {
    std::map<std::pair<int, int>, int> said, sided;  // (turn, tracks): how many songs say so clearly
    std::map<int, std::pair<int, int>> front;  // turn: how many songs, how many with 16 bytes in front
    for (const Song& song : songs_) {
      const Look& c = song.own;
      if (c.clear && c.tracks > 2) ++said[{c.turn, c.tracks}];
      if (c.sided) ++sided[{c.turn, c.sided}];
      if (c.joins >= 60) ++front[c.turn].first, front[c.turn].second += c.lead > 0;
    }
    for (Song& song : songs_) {
      Look& c = song.own;
      const auto f = front.find(c.turn);
      const int songs = f == front.end() ? 0 : f->second.first, leads = f == front.end() ? 0 : f->second.second;
      const int lead = leads >= 3 && leads * 10 >= songs * 6 && c.turn % kPsPiece == 0 ? 16 : leads >= 3 || c.better > 0.8 ? c.lead : 0;
      if (lead != c.lead) c.lead = lead, judge(c);
      if (c.sided && !c.strong && sided[{c.turn, c.sided}] < 3) c.sided = 0;
      if (c.tracks > 2 && !(c.strong || (c.clear && said[{c.turn, c.tracks}] >= 2))) c.tracks = 0, c.clear = false;
      if (c.tracks != 1 && !c.clear && !c.sided) {
        int most = 2;
        Look best;
        for (const auto& [way, n] : said) {
          if (n <= most || song.sound->size < int64_t(way.first) * way.second * 5) continue;
          Look other = way.first == c.turn ? c : look(*song.sound, way.first);
          const size_t k = size_t(way.second);
          if (other.v.empty() || other.v[k] > std::min(other.v[k - 1], other.v[k + 1]) - 0.04 || other.v[k] > other.low + 0.08) continue;
          other.tracks = way.second, best = other, most = n;
        }
        if (best.tracks) c = best;
      }
      settle(*song.sound, c);
    }
    songs_.clear();
  }

private:
  struct Look {
    int turn = 0, lead = 0, tracks = 0, sided = 0;
    int64_t joins = 0;
    double stands = 0, low = 9, better = 0;
    bool clear = false, strong = false;  // strong: to be believed though no other song of the file says so
    std::vector<double> v, rough[2];
  };
  struct Song { RawSound* sound; Look own; };

  Look look(const RawSound& s, int turn) {
    Look c;
    c.turn = turn, c.joins = std::min<int64_t>(s.size / turn, 800);
    if (!psJoins(file_, s.offset, s.size, turn, c.rough)) return c;
    double low[2] = {9, 9};
    for (int l = 0; l < 2; ++l) for (int k = 1; k < kSided + 6; ++k) if (k <= 10 || k > kSided) low[l] = std::min(low[l], c.rough[l][size_t(k)]);
    c.better = low[0] - low[1];
    if (c.better > 0.35 && low[0] > 0.3) c.lead = 16;
    judge(c);
    if (std::getenv("PSSAY")) {
      std::fprintf(stderr, "PS %llx turn %d lead %d tracks %d%s (%.1f) sided %d:", static_cast<unsigned long long>(s.offset), turn, c.lead, c.tracks, c.clear ? " clear" : "", c.stands, c.sided);
      for (int j = 1; j < kSided + 6; ++j) std::fprintf(stderr, j == kSided ? " |" : " %.2f", c.v[size_t(j)]);
      std::fprintf(stderr, "\n");
    }
    return c;
  }

  // A number of tracks is right where the joins are smooth and at the numbers beside it they aren't: how far it stands out from
  // the numbers that don't divide by it, measured by how much those differ among themselves.
  static void judge(Look& c) {
    const std::vector<double>& v = c.v = c.rough[c.lead ? 1 : 0];
    c.tracks = c.sided = 0, c.stands = 0, c.clear = c.strong = false, c.low = 9;
    if (v.empty()) return;
    for (int k = 1; k <= 10; ++k) c.low = std::min(c.low, v[size_t(k)]);
    for (int k = 1; k <= 10 && !c.tracks; ++k) {
      if (v[size_t(k)] > c.low + 0.12) continue;
      std::vector<double> o;
      for (int j = 1; j <= 16; ++j) if (v[size_t(j)] < 9 && (k > 2 ? j % k && (j + 1) % k && (j - 1) % k : k == 2 ? j % 2 == 1 : j > 2)) o.push_back(v[size_t(j)]);
      if (o.size() < 4) continue;
      std::sort(o.begin(), o.end());
      const double middle = o[o.size() / 2];
      if (middle - v[size_t(k)] < 0.12) continue;
      for (double& x : o) x = std::abs(x - middle);
      std::sort(o.begin(), o.end());
      const double stands = (middle - v[size_t(k)]) / std::max(0.03, o[o.size() / 2] * 1.5);
      if (stands < 4) continue;
      c.tracks = k, c.stands = stands;
      if (k > 2) {
        const double side = std::min(v[size_t(k - 1)], v[size_t(k + 1)]) - v[size_t(k)];
        c.clear = side >= (k % 2 ? 0.15 : 0.08), c.strong = side >= 0.15 && stands >= 6;
      }
    }
    if (c.tracks && (c.tracks <= 2 || c.clear)) return;
    std::vector<double> o(v.begin() + 1, v.begin() + kSided);
    std::sort(o.begin(), o.end());
    int best = 0;
    double next = 9;
    for (int k = 1; k <= 5; ++k) {
      const double x = v[size_t(kSided + k)];
      if (!best || x < v[size_t(kSided + best)]) next = best ? v[size_t(kSided + best)] : 9, best = k; else next = std::min(next, x);
    }
    const double x = v[size_t(kSided + best)];
    if (x < o[o.size() / 2] - 0.2 && x < next - 0.08 && x < o[0] - 0.04) c.sided = best, c.tracks = 0, c.strong = x < o[0] - 0.12 && x < next - 0.15;
  }

  // (Where pieces of kPsPiece bytes make up a turn, each has its 16 bytes.)
  static void front(RawSound& s, int lead) {
    if (lead) s.period = std::min(s.block, kPsPiece), s.skip = lead;
  }

  void settle(RawSound& s, const Look& c) {
    const int lead = c.lead, k = c.tracks;
    if (c.sided > 1 && c.turn == kPsPiece && s.size >= int64_t(c.turn) * 4 * c.sided * 3) {
      s.channels = 2, s.codec = 'x', s.block = c.turn * 4, s.period = c.sided, s.skip = lead, s.beside = std::string(size_t(c.sided), 's');
      return;
    }
    if (c.sided == 1) s.channels = 2, s.block = c.turn * 2;
    else if (k) s.channels = 2, s.block = c.turn;
    if (k == 1) {
      const auto sides = psTracks(file_, s, 2, lead, 20);
      if (sides.size() == 2) {
        std::vector<float> l = sides[0], r = sides[1];
        steps(l), steps(r);
        if (std::abs(alike(l.data(), r.data(), int(l.size()))) < 0.08) {
          front(s, lead);
          s.channels = 1, s.block = 0;
          return;
        }
      }
    }
    if (k >= 3 && s.size >= int64_t(s.block) * k * 5) {
      const auto tracks = psTracks(file_, s, k, lead, 24);
      if (int(tracks.size()) == k) {
        const auto same = psRhythm(tracks);
        // Which neighbours are the two sides of one thing: the best way of pairing them; what is left over is heard on both sides.
        const double least = k % 2 ? 0.3 : 0.1;
        std::vector<double> sum(size_t(k) + 1);
        std::vector<bool> pair(size_t(k) + 1);
        double surest = 0;
        for (int i = 1; i <= k; ++i) {
          sum[size_t(i)] = sum[size_t(i - 1)];
          if (i < 2) continue;
          const double here = same[size_t(i - 2)][size_t(i - 1)];
          surest = std::max(surest, here);
          if (sum[size_t(i - 2)] + here - least > sum[size_t(i)]) sum[size_t(i)] = sum[size_t(i - 2)] + here - least, pair[size_t(i)] = true;
        }
        if (surest >= 0.5) {
          std::string roles(size_t(k), 'c');
          for (int i = k; i > 0;) if (pair[size_t(i)]) roles[size_t(i - 2)] = 'l', roles[size_t(i - 1)] = 'r', i -= 2; else --i;
          s.codec = 'x', s.period = k, s.skip = lead, s.beside = roles;
          return;
        }
      }
    }
    if (lead && s.channels == 2) {
      const int pieces = (s.block + kPsPiece - 1) / kPsPiece;
      front(s, lead);
      s.block -= pieces * lead;
    }
  }

  Source& file_;
  std::vector<Song> songs_;
};

// Those that still seem to have one track, listened to closely; what turns out to be two is then counted like the others.
void twinsAndMore(Source& file, const std::vector<RawSound*>& sounds, const std::function<bool()>& more, std::map<const RawSound*, std::vector<RawSound>>* glued) {
  std::map<RawSound*, RawSound> were;
  for (RawSound* s : sounds) were[s] = *s;
  const auto seams = [&] { if (glued) psCut(file, sounds, *glued, more && !std::getenv("SOLUTION") && !std::getenv("FRESH") ? 0x400000 : 0); };
  if (!psTwins(file, sounds, more, glued)) return seams();
  std::vector<std::pair<RawSound*, RawSound>> changed;
  for (const auto& [s, was] : were) if (s->codec == 'p' && s->channels == 2 && (s->offset != was.offset || s->block != was.block || s->channels != was.channels)) changed.push_back({s, *s});
  if (glued) for (auto& [s, more] : *glued) for (RawSound& one : more) if (one.codec == 'p' && one.channels == 2) changed.push_back({&one, one});
  PsCounter again(file);
  for (auto& [s, now] : changed) again.add(s, {s->block});
  again.finish();
  // (That left and right are alike is the better proof: only more tracks than two are believed here.)
  for (auto& [s, now] : changed) if (s->codec != 'x') *s = now;
  seams();
}

} // namespace

void psRecount(Source& file, const std::vector<RawSound*>& sounds, std::map<const RawSound*, std::vector<RawSound>>* glued) {
  PsCounter counter(file);
  std::map<RawSound*, RawSound> were;
  for (RawSound* s : sounds) {
    were[s] = *s;
    std::vector<int> turns{s->block};
    for (int b : {65536, 32768, 16384, 8192, 131072}) if (b != s->block) turns.push_back(b);
    counter.add(s, turns);
  }
  counter.finish();
  // (Two sides found before don't become one: pieces longer than were tried sound like that.)
  for (auto& [s, was] : were) if (s->codec == 'p' && s->channels == 1 && was.channels > 1) *s = was;
  twinsAndMore(file, sounds, nullptr, glued);
}

void psShape(Container& container, std::vector<PsFound>& found, const std::function<bool(double done)>& more) {
  // The longest of each file are heard; the short ones follow them.
  std::map<std::string, std::vector<PsFound*>> files;
  for (PsFound& f : found) files[f.file].push_back(&f);
  size_t done = 0;
  std::vector<std::pair<PsFound*, double>> music;  // for the speed
  std::vector<PsFound> hung;  // songs found on the end of others
  for (auto& [path, sounds] : files) {
    const Entry* entry = container.find(path);
    auto file = entry ? container.open(*entry) : nullptr;
    if (!file) continue;
    std::vector<PsFound*> order = sounds;
    std::sort(order.begin(), order.end(), [](const PsFound* a, const PsFound* b) { return a->at.end - a->at.start > b->at.end - b->at.start; });
    // The first few are looked at from scratch; what they say is then tried on the others.
    constexpr size_t kFresh = 5, kHeard = 200;
    int fresh = 40;  // long looks this file may still have
    std::map<int, double> votes;
    std::map<const PsFound*, std::vector<PsWeave>> heard;
    for (size_t i = 0; i < order.size() && i < kHeard; ++i) {
      if (more && !more(double(done) / double(found.size()))) return;
      ++done;
      std::vector<int> hints;
      if (i >= kFresh) {
        std::vector<std::pair<double, int>> best;
        for (const auto& [b, v] : votes) if (v >= 0.3) best.push_back({v, b});
        std::sort(best.rbegin(), best.rend());
        for (size_t k = 0; k < best.size() && k < 3; ++k) hints.push_back(best[k].second);
        // Nothing yet: a few more are given the long look, then they are taken to have one channel.
        if (hints.empty() && i >= kFresh * 3) break;
      }
      auto& ways = heard[order[i]] = psWeaves(*file, order[i]->at, hints);
      // Not woven like the others (some files give every sound its own size of block): looked at from scratch.
      if (!hints.empty() && (ways.empty() || ways[0].sure < 0.1) && fresh-- > 0) ways = psWeaves(*file, order[i]->at);
      for (size_t k = 0; k < ways.size() && k < 3; ++k) {
        const PsWeave& w = ways[k];
        if (w.sure >= 0.06) votes[w.block] += std::min(w.sure, 0.6);
      }
    }
    done += order.size() - heard.size();
    int block = 0;
    double most = 0.1;
    for (const auto& [b, v] : votes) if (v > most) block = b, most = v;
    PsCounter counter(*file);
    size_t stereo = 0;
    for (size_t i = 0; i < order.size(); ++i) {
      PsFound& f = *order[i];
      PsWeave way{1, 0, 0, 0, 0};
      const auto known = heard.find(order[i]);
      if (known == heard.end()) {
        if (block && stereo * 2 > heard.size()) way = {2, block, 0, 0, 0}, psFilling(*file, f.at, way);
      } else {
        for (const PsWeave& w : known->second) {
          // Its own clear word first, then the file's.
          if (w.sure >= 0.25 || (w.block == block && w.sure >= 0.06)) {
            way = w, way.channels = 2;
            break;
          }
        }
        if (way.channels == 2) ++stereo;
        // (A quiet or very wide one among many clear ones.)
        else if (block && stereo >= 3 && stereo * 5 > i * 4) way = {2, block, 0, 0, 0}, psFilling(*file, f.at, way);
      }
      if (way.channels != 2) way = {1, 0, 0, 0, 0};
      RawSound& s = f.sound;
      s.codec = 'p', s.rate = 44100, s.channels = way.channels, s.guessed = true;
      s.block = way.channels == 2 ? way.block - way.pad - way.lead : 0;
      s.offset = f.at.start;
      if (way.skip) {
        // The sound begins with silence, or its first block was taken for a sound of its own: it begins before the
        // first thing heard.
        const int64_t front = f.at.start + way.skip - int64_t(way.block) * 2;
        uint8_t piece[0x800] = {0xFF, 0xFF};
        const bool sound = front >= 0 && file->read(front + way.lead, piece, sizeof piece) && psSector(piece) != 0;
        s.offset = sound ? front : f.at.start + way.skip;
      }
      s.size = f.at.end - s.offset;
      const int64_t round = int64_t(way.block) * 2;
      if (way.channels == 2 && s.size % round < way.block) s.size -= s.size % round;
      // (Told as "of every block, the first bytes are something else", so it begins that much earlier.)
      if (way.pad && s.offset >= way.pad) s.period = way.block, s.skip = way.pad, s.offset -= way.pad;
      else if (way.pad) s.block = way.block;
      else if (way.lead) s.period = way.block, s.skip = way.lead;
      if (s.size < 0x4000) s.channels = 0;
      else if (i < 400 && !s.period) {
        std::vector<int> turns;
        for (const auto& [b, v] : votes) if (v >= 0.3) turns.push_back(b);
        for (int b : {65536, 32768, 16384, 8192, 131072}) if (std::find(turns.begin(), turns.end(), b) == turns.end()) turns.push_back(b);
        counter.add(&s, turns);
      }
    }
    counter.finish();
    {
      std::vector<RawSound*> all;
      for (size_t i = 0; i < order.size() && i < 400; ++i) all.push_back(&order[i]->sound);
      std::map<const RawSound*, std::vector<RawSound>> glued;
      twinsAndMore(*file, all, [&] { return !more || more(double(done) / double(found.size())); }, &glued);
      for (const PsFound* f : order) {
        const auto behind = glued.find(&f->sound);
        if (behind != glued.end()) for (const RawSound& s : behind->second) hung.push_back({path, {s.offset, s.offset + s.size}, s});
      }
      if (more && !more(double(done) / double(found.size()))) return;
    }
    for (size_t i = 0; i < order.size() && i < 10; ++i) if (order[i]->sound.samples() > 44100 * 20) music.push_back({order[i], double(order[i]->sound.samples())});
  }
  // One speed for all.
  // (Songs on two sides first: the longest pieces on one side are often a commentator's.)
  const auto sides = [](const auto& m) { return m.first->sound.codec == 'x' || m.first->sound.channels > 1; };
  std::sort(music.begin(), music.end(), [&](const auto& a, const auto& b) { return sides(a) != sides(b) ? sides(a) : a.second > b.second; });
  if (std::count_if(music.begin(), music.end(), sides) >= 3) music.erase(std::find_if_not(music.begin(), music.end(), sides), music.end());
  double side = 0, weight = 0;
  for (size_t i = 0; i < music.size() && i < 10; ++i) {
    if (more && !more(1)) return;
    const PsFound& f = *music[i].first;
    const Entry* entry = container.find(f.file);
    auto file = entry ? container.open(*entry) : nullptr;
    const RawSound& s = f.sound;
    if (s.codec == 'x') {
      const auto tracks = psTracks(*file, s, int(s.period), int(s.skip), 24);
      for (const auto& x : tracks) {
        const auto [re, im] = tuning(x, 44100);
        side += re / double(tracks.size()), weight += std::sqrt(re * re + im * im) / double(tracks.size());
      }
      continue;
    }
    const int64_t whole = s.period ? s.period : s.block, round = std::max<int64_t>(16, whole * s.channels);
    const int64_t size = std::min<int64_t>(s.size, 2 << 20) / round * round, at = s.offset + s.skip + (s.size - size) / 2 / round * round;
    std::vector<uint8_t> data(static_cast<size_t>(size));
    if (!file || !file->read(at, data.data(), data.size())) continue;
    const auto [re, im] = tuning(psUnweave(data.data(), data.size(), PsWeave{s.channels, int(whole), 1, 0, int(s.skip)}, 0), 44100);
    // (48000 heard as 44100 is 47 cents off: the other side of the circle.)
    side += re, weight += std::sqrt(re * re + im * im);
    if (std::getenv("PSSAY")) std::fprintf(stderr, "PSRATE %s %llx %dch %.0f s: %+.2f %+.2f\n", f.file.c_str(), static_cast<unsigned long long>(s.offset), s.channels, double(s.samples()) / 44100, re, im);
  }
  found.insert(found.end(), hung.begin(), hung.end());
  if (side < -0.25 && side < -0.5 * weight) for (PsFound& f : found) f.sound.rate = 48000;
}

} // namespace gamemusic
