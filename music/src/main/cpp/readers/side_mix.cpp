// Songs of more than two tracks: what each track gives the left and the right.
//
// The stream library adds tracks by turns (first to the left, second to the right, third to the left …). That is right for
// a song of several stereo layers, and wrong for a single track among them, which was heard on the left only, and for real
// surround sound, whose middle went to the left and whose bass went to the right. Nintendo's streams say themselves how
// loud each track is and where it stands (New Super Mario Bros. 2: two stereo tracks and a quiet single one).
#include "readers.h"

extern "C" {
#include "libvgmstream.h"
}

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <vector>

namespace gamemusic {

namespace {

// One track of a song: one or two channels, how loud (1: full) and where (-1 left … 1 right).
struct Part {
  int first = 0, second = -1;
  float loud = 1, place = 0;
};

// What the head of a Nintendo stream says. Empty: nothing.
std::vector<Part> partsOf(Source& file, int channels) {
  std::vector<uint8_t> d(size_t(std::min<int64_t>(file.size(), 0x4000)));
  if (d.size() < 0x80 || !file.read(0, d.data(), d.size())) return {};
  const bool little = d[4] == 0xFF && d[5] == 0xFE;
  auto u16 = [&](size_t at) { return at + 2 > d.size() ? 0u : little ? uint32_t(d[at] | d[at + 1] << 8) : uint32_t(d[at] << 8 | d[at + 1]); };
  auto u32 = [&](size_t at) { return little ? u16(at) | u16(at + 2) << 16 : u16(at) << 16 | u16(at + 2); };
  std::vector<Part> parts;
  auto add = [&](uint32_t loud, uint32_t pan, size_t list, size_t count) {
    if (count < 1 || count > 2 || list + count > d.size()) return false;
    Part p;
    p.first = d[list];
    if (count == 2) p.second = d[list + 1];
    // (Nothing at all: a track the game turns up by itself.)
    p.loud = loud == 0 || loud > 127 ? 1.f : float(loud) / 127;
    p.place = std::clamp((float(std::min(pan, 127u)) - 64) / 63, -1.f, 1.f);
    parts.push_back(p);
    return true;
  };
  if (!std::memcmp(d.data(), "CSTM", 4) || !std::memcmp(d.data(), "FSTM", 4)) {
    size_t info = 0;
    for (size_t i = 0; i < std::min(u16(0x10), 8u); ++i) if (u16(0x14 + i * 12) == 0x4000) info = u32(0x18 + i * 12) + 8;
    const uint32_t table = info ? u32(info + 12) : 0;
    if (!info || u16(info + 8) != 0x0101 || table > d.size()) return {};
    const size_t at = info + table, n = u32(at);
    for (size_t i = 0; i < n && i < 16; ++i) {
      const size_t one = at + u32(at + 4 + i * 8 + 4), list = one + u32(one + 8);
      if (one + 16 > d.size() || list + 4 > d.size() || !add(d[one], d[one + 1], list + 4, u32(list))) return {};
    }
  } else if (!std::memcmp(d.data(), "RSTM", 4)) {
    const size_t info = u32(0x10) + 8, at = info + u32(info + 12);
    if (at + 4 > d.size() || d[at + 1] != 1) return {};
    for (size_t i = 0; i < d[at] && i < 16; ++i) {
      const size_t one = info + u32(at + 4 + i * 8 + 4);
      if (one + 12 > d.size() || !add(d[one], d[one + 1], one + 9, d[one + 8])) return {};
    }
  } else if (!std::memcmp(d.data(), "BWAV", 4)) {
    // (Each channel for itself: left, right or middle.)
    const int n = d[14] | d[15] << 8;
    if (n != channels || 0x10 + size_t(n) * 0x4C > d.size()) return {};
    for (int c = 0; c < n; ++c) {
      const int where = d[0x12 + size_t(c) * 0x4C];
      if (where == 2) parts.push_back({c, -1, 1, 0});
      else if (where == 0 && c + 1 < n && d[0x12 + size_t(c + 1) * 0x4C] == 1) parts.push_back({c, c + 1, 1, 0}), ++c;
      else return {};
    }
  }
  // (Every channel once, or the list isn't understood.)
  std::vector<int> seen(size_t(channels), 0);
  for (const Part& p : parts) for (int c : {p.first, p.second}) if (c >= 0 && (c >= channels || seen[size_t(c)]++)) return {};
  if (std::any_of(seen.begin(), seen.end(), [](int n) { return n != 1; })) return {};
  return parts;
}

// Six tracks: is it surround sound (left, right, middle, bass, left and right behind)? Its fourth track holds deep bass only or
// nothing, and the third isn't like it. Listens to the beginning of [all], a song with every channel for itself.
bool surround(libvgmstream_t* all) {
  const int channels = all->format->channels, rate = all->format->sample_rate;
  if (channels != 6 || rate < 8000) return false;
  struct Low {  // two steps of a filter that leaves what lies under 200 Hz
    double b = 0, a1 = 0, a2 = 0, x1[2] = {}, x2[2] = {}, y1[2] = {}, y2[2] = {};
    double step(double x) {
      for (int i = 0; i < 2; ++i) {
        const double y = b * (x + 2 * x1[i] + x2[i]) - a1 * y1[i] - a2 * y2[i];
        x2[i] = x1[i], x1[i] = x, y2[i] = y1[i], y1[i] = y, x = y;
      }
      return x;
    }
  } low[2];
  const double k = std::tan(3.14159265358979 * 200 / rate), norm = 1 / (1 + 1.41421356 * k + k * k);
  for (Low& l : low) l.b = k * k * norm, l.a1 = 2 * (k * k - 1) * norm, l.a2 = (1 - 1.41421356 * k + k * k) * norm;
  double whole[2] = {}, deep[2] = {};
  std::vector<int16_t> heard(4096 * size_t(channels));
  // (Silence, with the noise of its packing. Both silent: on until one is heard.)
  int64_t at = 0;
  auto silent = [&](int c) { return whole[c] < double(std::max<int64_t>(at, 1)) * 16; };
  while (at < int64_t(rate) * (silent(0) && silent(1) ? 120 : 24) && !all->decoder->done) {
    if (libvgmstream_fill(all, heard.data(), 4096) < 0 || all->decoder->buf_samples <= 0) break;
    for (int i = 0; i < all->decoder->buf_samples; ++i)
      for (int c = 0; c < 2; ++c) {
        const double x = heard[size_t(i) * 6 + 2 + size_t(c)], y = low[c].step(x);
        whole[c] += x * x, deep[c] += y * y;
      }
    at += all->decoder->buf_samples;
  }
  libvgmstream_reset(all);
  if (std::getenv("MIXSAY")) std::fprintf(stderr, "side mix: surround? %.1f s, third %.0f (deep %.2f), fourth %.0f (deep %.2f)\n", double(at) / rate,
      std::sqrt(whole[0] / double(std::max<int64_t>(at, 1))), deep[0] / (whole[0] + 1), std::sqrt(whole[1] / double(std::max<int64_t>(at, 1))), deep[1] / (whole[1] + 1));
  if (silent(1)) return !silent(0);
  if (silent(0)) return deep[1] > whole[1] * 0.2;  // (Bayonetta: nothing in the middle, and a bass track that is often quiet)
  return deep[1] > whole[1] * 0.9 && deep[0] < whole[0] * 0.75;
}

// Which tracks are two sides of one layer, and which stand for themselves: a voice, a bell, the drums of Ghost Recon 2, every
// instrument of Link's Awakening's ensemble? The two sides of a layer get louder and softer together, and mostly their waves
// are alike as well. Listens to the beginning of [all], a song with every channel for itself.
std::vector<Part> layers(libvgmstream_t* all) {
  const size_t channels = size_t(all->format->channels);
  const int rate = all->format->sample_rate, moment = std::max(1, rate / 20);
  std::vector<std::vector<float>> loud(channels);
  std::vector<double> sum(channels, 0), whole(channels, 0), both(channels, 0);  // (both: with the next track)
  std::vector<int16_t> heard(4096 * channels);
  int filled = 0;
  for (int64_t at = 0; at < int64_t(rate) * 30 && !all->decoder->done;) {
    if (libvgmstream_fill(all, heard.data(), 4096) < 0 || all->decoder->buf_samples <= 0) break;
    for (int i = 0; i < all->decoder->buf_samples; ++i) {
      const int16_t* now = &heard[size_t(i) * channels];
      for (size_t c = 0; c < channels; ++c) {
        const double x = now[c];
        sum[c] += x * x, whole[c] += x * x;
        if (c + 1 < channels) both[c] += x * now[c + 1];
      }
      if (++filled < moment) continue;
      for (size_t c = 0; c < channels; ++c) loud[c].push_back(float(std::log(sum[c] / moment + 100))), sum[c] = 0;
      filled = 0;
    }
    at += all->decoder->buf_samples;
  }
  libvgmstream_reset(all);
  // The middle difference of two tracks' loudness.
  auto apart = [&](size_t a, size_t b) {
    double d = 0;
    for (size_t i = 0; i < loud[a].size(); ++i) d += std::fabs(loud[a][i] - loud[b][i]);
    return d / double(std::max<size_t>(loud[a].size(), 1));
  };
  // What it costs to call a track and the next one a layer. Too much: they are none.
  constexpr double kNever = 1000;
  std::vector<double> pair(channels, kNever), price(channels, kNever);
  for (size_t c = 0; c + 1 < channels; ++c) {
    const double far_ = apart(c, c + 1), alike = std::max(0.0, both[c] / std::sqrt(whole[c] * whole[c + 1] + 1));
    const double cost = price[c] = far_ * (1 - 0.8 * alike);
    bool one = cost < 0.6;
    if (!one && cost < 1.2) {
      // (Not sure: then they must be closer to each other than to all others.)
      one = alike > 0.1;
      if (!one) {
        one = true;
        for (size_t o = 0; o < channels; ++o) if (o != c && o != c + 1 && std::min(apart(c, o), apart(c + 1, o)) * 0.6 < far_) one = false;
      }
    }
    if (one) pair[c] = cost + (c % 2 ? 0.1 : 0);
  }
  // (An even number, and most are layers: then a wide one, whose sides play different things, is likelier than two single tracks.)
  size_t none = 0;
  for (size_t c = 0; c + 1 < channels; c += 2) none += pair[c] == kNever;
  if (channels % 2 == 0 && none * 4 <= channels)
    for (size_t c = 0; c + 1 < channels; c += 2) if (pair[c] == kNever && price[c] < 2.5) pair[c] = 1.8;
  // The cheapest way through all tracks. (A single one costs as much as an unlikely layer.)
  std::vector<double> least(channels + 1, 0);
  std::vector<bool> two(channels, false);
  for (size_t c = channels; c-- > 0;) {
    least[c] = 1 + least[c + 1];
    if (c + 1 < channels && pair[c] + least[c + 2] < least[c]) least[c] = pair[c] + least[c + 2], two[c] = true;
  }
  std::vector<Part> parts;
  for (size_t c = 0; c < channels; c += two[c] ? 2 : 1) parts.push_back({int(c), two[c] ? int(c + 1) : -1});
  if (std::getenv("MIXSAY")) {
    std::fprintf(stderr, "side mix: %d tracks:", int(channels));
    for (const Part& p : parts) p.second < 0 ? std::fprintf(stderr, " %d", p.first) : std::fprintf(stderr, " %d+%d(%.2f)", p.first, p.second, pair[size_t(p.first)]);
    std::fprintf(stderr, "\n");
  }
  return parts;
}

} // namespace

bool sideMix(Source* file, void* song, std::vector<float>& left, std::vector<float>& right) {
  auto* all = static_cast<libvgmstream_t*>(song);
  const int channels = all->format->channels;
  if (channels < 3 || channels > 32) return false;
  std::vector<Part> parts;
  if (file) parts = partsOf(*file, channels);
  const bool said = !parts.empty();
  // (Nothing to change: stereo tracks, all as loud as each other and in the middle.)
  if (said && std::all_of(parts.begin(), parts.end(), [&](const Part& p) { return p.second == p.first + 1 && p.first % 2 == 0 && p.place == 0 && p.loud == parts[0].loud; })) return false;
  left.assign(size_t(channels), 0), right.assign(size_t(channels), 0);
  const float half = std::sqrt(0.5f);
  if (!said) {
    bool around = surround(all);
    if (!around) {
      parts = layers(all);
      if (std::all_of(parts.begin(), parts.end(), [](const Part& p) { return p.second >= 0; })) return false;
      // (Two layers and two single tracks between them: left, right, middle, bass, left and right behind.)
      around = channels == 6 && parts.size() == 4 && parts[0].second == 1 && parts[3].second == 5;
    }
    if (around) {
      // (The bass track is left out, as everywhere where surround sound is played on two sides.)
      for (std::vector<float>* side : {&left, &right}) (*side)[side == &left ? 0 : 1] = half, (*side)[2] = half * half, (*side)[side == &left ? 4 : 5] = half * half;
      return true;
    }
  }
  // As loud together as tracks that have nothing to do with each other are.
  float power = 0;
  for (const Part& p : parts) power += p.loud * p.loud * (p.second < 0 ? 0.5f : 1);
  const float whole = 1 / std::sqrt(std::max(power, 0.01f));
  for (const Part& p : parts) {
    const float l = whole * p.loud * std::min(1.f, 1 - p.place), r = whole * p.loud * std::min(1.f, 1 + p.place);
    if (p.second >= 0) left[size_t(p.first)] += l, right[size_t(p.second)] += r;
    else {
      const float turn = (p.place + 1) * 0.785398163f;
      left[size_t(p.first)] += whole * p.loud * std::cos(turn), right[size_t(p.first)] += whole * p.loud * std::sin(turn);
    }
  }
  return true;
}

} // namespace gamemusic
