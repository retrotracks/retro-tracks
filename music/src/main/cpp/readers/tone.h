// Measures that tell music from other sounds by listening.
#pragma once

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdint>
#include <vector>

namespace gamemusic {

// How far single notes stand out of what is around them: the mean, over many moments, of how flat the spectrum is against
// a smoothed copy of itself. Noise of any colour gives -0.577 (a constant of nature), so wind, rain and machines stay
// near it; anything with notes falls below -0.7, most music far below.
class ToneMeter {
public:
  void add(float value) {
    window_[size_t(at_++)] = value;
    if (at_ < kSize) return;
    if (turn_++ % 3 == 0) measure();
    at_ = 0;
  }
  double value() const { return count_ ? sum_ / count_ : 0; }

private:
  static constexpr int kSize = 4096;
  void measure() {
    struct Table {
      std::vector<std::complex<float>> turn = std::vector<std::complex<float>>(kSize / 2);
      std::vector<float> window = std::vector<float>(kSize);
      std::vector<int> place = std::vector<int>(kSize);
      Table() {
        for (int i = 0; i < kSize / 2; ++i) turn[size_t(i)] = std::polar(1.0f, float(-2 * M_PI * i / kSize));
        for (int i = 0; i < kSize; ++i) window[size_t(i)] = float(0.5 - 0.5 * std::cos(2 * M_PI * i / kSize)), place[size_t(i)] = i ? place[size_t(i / 2)] / 2 + (i & 1) * kSize / 2 : 0;
      }
    };
    static const Table table;
    std::vector<std::complex<float>> f(kSize);
    double loud = 0;
    for (int i = 0; i < kSize; ++i) loud += std::abs(window_[size_t(i)]), f[size_t(table.place[size_t(i)])] = window_[size_t(i)] * table.window[size_t(i)];
    if (loud < kSize * 0.0008) return;
    for (int half = 1; half < kSize; half *= 2)
      for (int from = 0; from < kSize; from += half * 2)
        for (int i = 0; i < half; ++i) {
          const auto a = f[size_t(from + i)], b = f[size_t(from + i + half)] * table.turn[size_t(i * (kSize / 2 / half))];
          f[size_t(from + i)] = a + b, f[size_t(from + i + half)] = a - b;
        }
    // (From 12 to 420 of 2048 steps: 130 Hz to 4.5 kHz at 44.1 kHz.)
    constexpr int kFrom = 12, kTo = 420, kAround = 20;
    float power[kTo + kAround + 1];
    for (int i = 0; i <= kTo + kAround; ++i) power[i] = std::norm(f[size_t(i)]) + 1e-12f;
    double sum = 0, run = 0;
    int in = 0;
    for (int i = 0; i < kFrom + kAround; ++i) run += power[i], ++in;
    for (int i = kFrom; i < kTo; ++i) {
      run += power[i + kAround], ++in;
      if (i - kAround - 1 >= 0) run -= power[i - kAround - 1], --in;
      sum += std::log(power[i]) - std::log(std::max(1e-12, run / in));
    }
    sum_ += sum / (kTo - kFrom), ++count_;
  }
  std::vector<float> window_ = std::vector<float>(kSize);
  int at_ = 0, turn_ = 0, count_ = 0;
  double sum_ = 0;
};

// Is a long recording a song or a scene with people talking? Told from all of it, as it goes by: talk is full of gaps; music
// has few of them and a beat, or notes that stand out.
class SongMeter {
public:
  explicit SongMeter(int rate) : tenth_(std::max(1, rate / 10)), fiftieth_(std::max(1, rate / 50)) {}
  void add(float v) {
    tone_.add(v);
    const float step = seen_ ? v - last_ : 0;
    last_ = v, seen_ = true;
    loud_ += v * v, sharp_ += step * step;
    if (++inLoud_ == tenth_) levels_.push_back(float(std::sqrt(loud_ / tenth_))), loud_ = 0, inLoud_ = 0;
    if (++inSharp_ == fiftieth_) edges_.push_back(float(std::log(1e-4 + std::sqrt(sharp_ / fiftieth_)))), sharp_ = 0, inSharp_ = 0;
  }
  double tone() const { return tone_.value(); }
  // The share of tenths of a second far below the usual level.
  double gaps() const {
    if (levels_.empty()) return 1;
    std::vector<float> sorted = levels_;
    std::sort(sorted.begin(), sorted.end());
    const float usual = sorted[sorted.size() * 7 / 10] * 0.18f;
    return double(std::count_if(levels_.begin(), levels_.end(), [&](float v) { return v < usual; })) / double(levels_.size());
  }
  // How much the sound's attacks come back at one same distance, of 0.3 to 2 seconds.
  double beat() const {
    if (edges_.size() < 500) return 0;
    std::vector<float> rise(edges_.size() - 1);
    double mean = 0, all = 0, best = 0;
    for (size_t i = 0; i < rise.size(); ++i) mean += rise[i] = std::max(0.0f, edges_[i + 1] - edges_[i]);
    mean /= double(rise.size());
    for (float& r : rise) r -= float(mean), all += r * r;
    for (size_t lag = 15; lag <= 100 && all > 0; ++lag) {
      double sum = 0;
      for (size_t i = lag; i < rise.size(); ++i) sum += rise[i] * rise[i - lag];
      best = std::max(best, sum / all);
    }
    return best;
  }

private:
  ToneMeter tone_;
  int tenth_, fiftieth_, inLoud_ = 0, inSharp_ = 0;
  bool seen_ = false;
  float last_ = 0;
  double loud_ = 0, sharp_ = 0;
  std::vector<float> levels_, edges_;
};

}  // namespace gamemusic
