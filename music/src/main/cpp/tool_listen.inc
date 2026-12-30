// How a game's songs sound, in numbers (for tools/soundtracks/listen.py): what a change of the reader did to any game's songs,
// and which songs go wrong when they come round a second time. LISTEN=1 prints one line for every piece of music:
//   HEARD <tab> file#subsong <tab> seconds <tab> round <tab> its worst part <tab> levels, a word for each place
// round: how alike the song is when it comes round (1: the same; -: it has no loop, or it is a recording, which can't go wrong).
// levels: at six places, a second and a half each, how loud 20 bands are: one character each, 2 dB a step, '!' for silence.
class Listening {
 public:
  explicit Listening(int rate) : rate_(rate), size_(rate > 20000 ? 4096 : 2048), window_(size_), turn_(size_ / 2), band_(size_ / 2 + 1, -1) {
    for (int i = 0; i < size_; ++i) window_[size_t(i)] = float(0.5 - 0.5 * std::cos(2 * 3.14159265358979 * i / size_));
    for (int i = 0; i < size_ / 2; ++i) turn_[size_t(i)] = std::polar(1.0f, float(-2 * 3.14159265358979 * i / size_));
    const double low = 60, high = std::min(rate / 2.0, 9000.0);
    for (int i = 0; i <= size_ / 2; ++i) {
      const double f = double(i) * rate / size_;
      if (f >= low && f < high) band_[size_t(i)] = int(std::log(f / low) / std::log(high / low) * kBands);
    }
  }
  static constexpr int kBands = 60;
  int size() const { return size_; }
  // The levels of one moment, in dB.
  std::array<float, kBands> at(const float* x) const {
    std::vector<std::complex<float>> v(static_cast<size_t>(size_));
    for (int i = 0, j = 0; i < size_; ++i) {
      v[size_t(j)] = x[i] * window_[size_t(i)];
      int bit = size_ >> 1;
      for (; j & bit; bit >>= 1) j ^= bit;
      j ^= bit;
    }
    for (int n = 2; n <= size_; n <<= 1)
      for (int i = 0; i < size_; i += n)
        for (int k = 0; k < n / 2; ++k) {
          const auto a = v[size_t(i + k)], b = v[size_t(i + k + n / 2)] * turn_[size_t(k * (size_ / n))];
          v[size_t(i + k)] = a + b, v[size_t(i + k + n / 2)] = a - b;
        }
    std::array<float, kBands> out{};
    for (int i = 0; i <= size_ / 2; ++i) if (band_[size_t(i)] >= 0) out[size_t(band_[size_t(i)])] += std::norm(v[size_t(i)]);
    for (float& o : out) o = 10 * std::log10(o + 1e4f);
    return out;
  }
  static float like(const std::array<float, kBands>& a, const std::array<float, kBands>& b) {
    float ma = 0, mb = 0, ab = 0, aa = 0, bb = 0;
    for (int i = 0; i < kBands; ++i) ma += a[size_t(i)] / kBands, mb += b[size_t(i)] / kBands;
    for (int i = 0; i < kBands; ++i) {
      const float x = a[size_t(i)] - ma, y = b[size_t(i)] - mb;
      ab += x * y, aa += x * x, bb += y * y;
    }
    // (Two moments of silence are alike.)
    if (aa < 60 && bb < 60) return 1;
    return ab / std::sqrt(aa * bb + 1e-6f);
  }

 private:
  int rate_, size_;
  std::vector<float> window_;
  std::vector<std::complex<float>> turn_;
  std::vector<int> band_;
};

// `seconds` of the song from there on, as one channel.
std::vector<float> listenTo(Player& player, double from, double seconds) {
  const double rate = player.sampleRate();
  const int64_t at = std::max<int64_t>(0, int64_t(from * rate));
  if (at != player.position()) player.seek(at);
  std::vector<float> out;
  std::vector<int16_t> block(8192);
  const size_t want = size_t(seconds * rate);
  while (out.size() < want) {
    const int n = player.render(block.data(), int(std::min<size_t>(4096, want - out.size())));
    if (n <= 0) break;
    for (int i = 0; i < n; ++i) out.push_back((block[size_t(i) * 2] + block[size_t(i) * 2 + 1]) * 0.5f);
  }
  return out;
}

int listen(Container& container, const std::vector<Track>& tracks, const std::function<double()>& seconds) {
  // LISTEN=1: the levels; 2: also the second round; 3: only that. LISTENTO: how many seconds in the levels go (100), LISTENMOST: how many songs.
  const int what = std::atoi(getenv("LISTEN")), most = getenv("LISTENMOST") ? std::atoi(getenv("LISTENMOST")) : 1 << 30;
  const bool rounds = what > 1;
  const double upTo = getenv("LISTENTO") ? std::atof(getenv("LISTENTO")) : 100;
  std::map<int, std::unique_ptr<Listening>> ears;
  int heard = 0;
  for (const Track& t : tracks) {
    if (!t.music) continue;
    if (heard >= most) break;
    std::string levels, round = "-", worst = "-";
    int rate = 0;
    if (what > 2) {
      if (!t.loops || t.loopEnd <= t.loopStart || chipSongPath(t.file)) continue;
      Player player(container, t, false);
      if (!player.ok() || (rate = player.sampleRate()) < 4000) continue;
#ifndef LISTEN_OLD
      if (player.recorded()) continue;
#endif
      if (!ears[rate]) ears[rate] = std::make_unique<Listening>(rate);
    } else {
      Player player(container, t, false);
      if (!player.ok() || (rate = player.sampleRate()) < 4000) { std::printf("HEARD\t%s#%d\t%.1f\t-\t-\tno\n", t.file.c_str(), t.subsong, t.play); continue; }
      auto& ear = ears[rate];
      if (!ear) ear = std::make_unique<Listening>(rate);
      for (const double at : {0.3, 5.0, 15.0, 30.0, 60.0, 100.0}) {
        if (at > 1 && (at + 2 > t.play || at > upTo)) break;
        const auto x = listenTo(player, at, 1.5);
        std::array<float, Listening::kBands> sum{};
        int n = 0;
        for (size_t i = 0; i + size_t(ear->size()) <= x.size(); i += size_t(ear->size()), ++n) {
          const auto one = ear->at(x.data() + i);
          for (size_t b = 0; b < one.size(); ++b) sum[b] += std::pow(10.0f, one[b] / 10);
        }
        if (!levels.empty()) levels += ' ';
        for (int b = 0; b < 20; ++b) {
          const float p = n ? (sum[size_t(b * 3)] + sum[size_t(b * 3 + 1)] + sum[size_t(b * 3 + 2)]) / float(n) : 0;
          levels += char('!' + std::clamp(int((10 * std::log10(p + 1) - 46) / 2 + .5f), 0, 90));
        }
      }
    }
#ifndef LISTEN_OLD
    if (rounds && t.loops && t.loopEnd > t.loopStart && t.sampleRate > 0 && !chipSongPath(t.file)) {
      const double from = double(t.loopStart) / t.sampleRate, length = double(t.loopEnd - t.loopStart) / t.sampleRate;
      Player player(container, t, false);
      if (player.ok() && !player.recorded() && length >= 2 && t.play >= from + length * 1.9) {
        const auto& ear = *ears[rate];
        std::vector<std::pair<double, double>> parts;
        if (length <= 14) parts.push_back({from + .1, length - .6});
        else for (const double at : {.03, .3, .6, .88}) parts.push_back({from + length * at, std::min(4.0, length * (1 - at) - .5)});
        std::vector<std::vector<float>> first, second;
        for (const auto& [at, n] : parts) first.push_back(listenTo(player, at, n));
        for (const auto& [at, n] : parts) second.push_back(listenTo(player, at + length - .06, n + .12));
        const size_t hop = size_t(rate / 10), size = size_t(ear.size());
        std::vector<std::vector<std::array<float, Listening::kBands>>> a(parts.size());
        for (size_t p = 0; p < parts.size(); ++p) for (size_t i = 0; i + size <= first[p].size(); i += hop) a[p].push_back(ear.at(first[p].data() + i));
        // (The list gives the loop to the note; the sound may lie some milliseconds beside it.)
        double best = -2;
        size_t shift = 0;
        for (int ms = 0; ms <= 120; ms += 6) {
          const size_t off = size_t(ms * rate / 1000);
          double sum = 0;
          int n = 0;
          for (size_t p = 0; p < parts.size(); ++p) for (size_t k = 0; k < a[p].size(); k += 4) if (k * hop + off + size <= second[p].size()) sum += Listening::like(a[p][k], ear.at(second[p].data() + k * hop + off)), ++n;
          if (n && sum / n > best) best = sum / n, shift = off;
        }
        double all = 0, least = 2;
        int count = 0;
        for (size_t p = 0; p < parts.size(); ++p) {
          double sum = 0;
          int n = 0;
          for (size_t k = 0; k < a[p].size(); ++k) if (k * hop + shift + size <= second[p].size()) sum += Listening::like(a[p][k], ear.at(second[p].data() + k * hop + shift)), ++n;
          if (n) all += sum, count += n, least = std::min(least, sum / n);
          if (getenv("LISTENSAY")) std::printf("PART\t%s#%d\t%.2f+%.2f (+%.3f), %zu ms: %.3f of %d\n", t.file.c_str(), t.subsong, parts[p].first, parts[p].second, length, shift * 1000 / size_t(rate), n ? sum / n : 0.0, n);
        }
        char text[32];
        if (count) std::snprintf(text, sizeof text, "%.3f", all / count), round = text, std::snprintf(text, sizeof text, "%.3f", least), worst = text;
      }
    }
#endif
    std::printf("HEARD\t%s#%d\t%.1f\t%s\t%s\t%s\n", t.file.c_str(), t.subsong, t.play, round.c_str(), worst.c_str(), levels.c_str());
    std::fflush(stdout);
    ++heard;
  }
  std::printf("LISTENED\t%d\t%.1f\n", heard, seconds());
  return 0;
}
