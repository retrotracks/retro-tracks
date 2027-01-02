#include "paula_song.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace gamemusic {

bool PaulaSong::is(const uint8_t* b, size_t size) { return size >= 40 && !std::memcmp(b, "PAULASNG", 8); }

std::unique_ptr<PaulaSong> PaulaSong::open(std::vector<uint8_t> bytes) {
  if (!is(bytes.data(), bytes.size())) return nullptr;
  auto song = std::unique_ptr<PaulaSong>(new PaulaSong);
  song->bytes_ = std::move(bytes);
  const std::vector<uint8_t>& b = song->bytes_;
  auto n = [&](size_t at, int many) { uint64_t v = 0; for (int i = many; i-- > 0;) v = v << 8 | b[at + size_t(i)]; return v; };
  song->clock_ = double(n(8, 4)), song->until_ = int64_t(n(12, 8)), song->loop_ = int64_t(n(20, 8));
  if (song->clock_ < 1e6 || song->until_ <= 0 || double(song->until_) > 3600 * song->clock_ || song->loop_ >= song->until_) return nullptr;
  const size_t blocks = size_t(n(28, 4));
  size_t at = 32;
  if (blocks > (b.size() - at) / 4) return nullptr;
  size_t from = at + blocks * 4;
  for (size_t i = 0; i < blocks; ++i, at += 4) {
    const size_t size = size_t(n(at, 4));
    if (size < 2 || size > b.size() - from) return nullptr;
    song->blocks_.push_back({from, uint32_t(size & ~size_t(1))}), from += size;
  }
  if (b.size() - from < 4) return nullptr;
  const size_t orders = size_t(n(from, 4));
  from += 4;
  if (orders > (b.size() - from) / 8) return nullptr;
  int64_t time = 0;
  song->orders_.reserve(orders);
  for (size_t i = 0; i < orders; ++i, from += 8) {
    time += int64_t(n(from, 4));
    const Order o{time, uint8_t(n(from + 4, 1)), uint32_t(n(from + 5, 3))};
    if (o.what < 4 && o.value >= blocks) return nullptr;
    song->orders_.push_back(o);
  }
  song->back_ = size_t(std::lower_bound(song->orders_.begin(), song->orders_.end(), song->loop_, [](const Order& o, int64_t t) { return o.at < t; }) - song->orders_.begin());
  song->restart();
  return song;
}

void PaulaSong::restart() {
  next_ = 0, time_ = 0, filter_ = false;
  for (Voice& v : voice_) v = Voice();
  std::memset(low_, 0, sizeof low_);
}

// The words that are over by then.
void PaulaSong::go(Voice& v, int64_t until) const {
  if (!v.on) return;
  while (v.ends <= until) {
    v.begins = v.ends, v.ends += 4 * int64_t(std::max<uint32_t>(v.period ? v.period : 65536, 100));
    if (++v.word * 2 >= blocks_[size_t(v.block)].second) v.word = 0;
  }
}

void PaulaSong::take(const Order& o) {
  if (o.what == 0x40) { filter_ = o.value != 0; return; }
  Voice& v = voice_[o.what & 3];
  go(v, o.at - 1);
  switch (o.what >> 4) {
    case 0:
      v.block = int(o.value), v.word = 0, v.on = true;
      v.begins = o.at, v.ends = o.at + 4 * int64_t(std::max<uint32_t>(v.period ? v.period : 65536, 100));
      break;
    case 1: v.period = o.value; break;
    case 2: v.volume = int(std::min<uint32_t>(o.value, 64)); break;
    case 3:
      if (v.on) v.held = float(int8_t(bytes_[blocks_[size_t(v.block)].first + v.word * 2 + 1]));
      v.on = false;
      break;
    default: break;
  }
}

void PaulaSong::render(int16_t* out, int frames) {
  const double step = clock_ / kRate;
  // (As loud as the other Amiga songs. Voices 1 and 4 are at the left, 2 and 3 at the right, not all the way.)
  static const float kLeft[4] = {0.85f, 0.53f, 0.53f, 0.85f}, kRight[4] = {0.53f, 0.85f, 0.85f, 0.53f};
  // (The filter behind the chip: twelve decibels an octave from 3.3 kHz on.)
  static const double w = std::tan(3.14159265358979 * 3275 / kRate), d = 1 / (1 + 1.41421356 * w + w * w), b0 = w * w * d, a1 = 2 * (w * w - 1) * d, a2 = (1 - 1.41421356 * w + w * w) * d;
  for (int i = 0; i < frames; ++i) {
    if (time_ >= double(until_)) {
      if (loop_ >= 0) {
        const int64_t round = until_ - loop_;
        while (next_ < orders_.size() && orders_[next_].at < until_) take(orders_[next_++]);
        for (Voice& v : voice_) { go(v, until_); v.begins -= round, v.ends -= round; }
        time_ -= double(round), next_ = back_;
      } else {
        for (Voice& v : voice_) v.volume = 0;
      }
    }
    const int64_t now = int64_t(time_);
    while (next_ < orders_.size() && orders_[next_].at <= now) take(orders_[next_++]);
    double sum[2] = {};
    for (int k = 0; k < 4; ++k) {
      Voice& v = voice_[k];
      go(v, now);
      if (!out) continue;
      float s = 0;
      if (v.on) {
        const auto& [from, size] = blocks_[size_t(v.block)];
        const double in = (time_ - double(v.begins)) * 2 / double(v.ends - v.begins);
        const uint32_t at = v.word * 2 + (in >= 1), then = at + 1 < size ? at + 1 : 0;
        const float a = float(int8_t(bytes_[from + at])), c = float(int8_t(bytes_[from + then]));
        s = a + (c - a) * float(in >= 1 ? in - 1 : std::max(0.0, in));
      } else if (v.held != 0) {
        s = v.held, v.held = std::fabs(v.held) < 0.01f ? 0 : v.held * 0.995f;
      }
      s *= float(v.volume) / 64.0f * 0.36f / 128.0f;
      sum[0] += s * kLeft[k], sum[1] += s * kRight[k];
    }
    if (out) {
      for (int k = 0; k < 2; ++k) {
        double* l = low_[k];
        const double x = sum[k], y = b0 * (x + 2 * l[0] + l[1]) - a1 * l[2] - a2 * l[3];
        l[1] = l[0], l[0] = x, l[3] = l[2], l[2] = std::fabs(y) < 1e-12 ? 0 : y;
        *out++ = int16_t(std::clamp((filter_ ? y : x) * 32767.0, -32768.0, 32767.0));
      }
    }
    time_ += step;
  }
}

} // namespace gamemusic
