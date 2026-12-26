#include "psadpcm.h"

#include <algorithm>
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

void psShape(Container& container, std::vector<PsFound>& found, const std::function<bool(double done)>& more) {
  // The longest of each file are heard; the short ones follow them.
  std::map<std::string, std::vector<PsFound*>> files;
  for (PsFound& f : found) files[f.file].push_back(&f);
  size_t done = 0;
  std::vector<std::pair<PsFound*, double>> music;  // for the speed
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
      if (i < 10 && s.samples() > 44100 * 20) music.push_back({&f, double(s.samples())});
    }
  }
  // One speed for all.
  std::sort(music.begin(), music.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
  double side = 0, weight = 0;
  for (size_t i = 0; i < music.size() && i < 10; ++i) {
    if (more && !more(1)) return;
    const PsFound& f = *music[i].first;
    const Entry* entry = container.find(f.file);
    auto file = entry ? container.open(*entry) : nullptr;
    const RawSound& s = f.sound;
    const int64_t whole = s.period ? s.period : s.block, round = std::max<int64_t>(16, whole * s.channels);
    const int64_t size = std::min<int64_t>(s.size, 2 << 20) / round * round, at = s.offset + s.skip + (s.size - size) / 2 / round * round;
    std::vector<uint8_t> data(static_cast<size_t>(size));
    if (!file || !file->read(at, data.data(), data.size())) continue;
    const auto [re, im] = tuning(psUnweave(data.data(), data.size(), PsWeave{s.channels, int(whole), 1, 0, int(s.skip)}, 0), 44100);
    // (48000 heard as 44100 is 47 cents off: the other side of the circle.)
    side += re, weight += std::sqrt(re * re + im * im);
  }
  if (side < -0.25 && side < -0.5 * weight) for (PsFound& f : found) f.sound.rate = 48000;
}

} // namespace gamemusic
