// H2O Entertainment's songs (Tetrisphere, The New Tetris): "DCM1", a tracker's song with all of its effects worked out
// beforehand. Each tick says for each channel, in a bit each, whether a new pitch (in Hertz), volume, place, sample,
// starting point or note follows. The songs and the samples are files in two tables of the cartridge: a count, that many
// places, the files. (Included by n64_music.cpp, after its unpackers.)

struct H2oArchive {
  struct Table { size_t at = 0, end = 0; std::vector<uint32_t> places; };  // of the cartridge
  std::vector<uint8_t> image;  // the cartridge from the songs' table to the end of the samples
  size_t from = 0;
  Table songs, samples;
  std::vector<int> numbers;  // the songs there are
};

namespace {

// A file's bytes, unpacked: "H2OS" (LZO1X) or "H2ON" (plain) and the size; anything else as it is.
std::vector<uint8_t> h2oFile(const H2oArchive& a, const H2oArchive::Table& t, size_t i) {
  if (i + 1 >= t.places.size()) return {};
  const size_t at = t.at - a.from + t.places[i], end = t.at - a.from + t.places[i + 1];
  if (end <= at || end > a.image.size()) return {};
  const uint8_t* d = a.image.data() + at;
  if (end - at > 8 && std::memcmp(d, "H2OS", 4) == 0) return lzo(d, end - at);
  if (end - at > 8 && std::memcmp(d, "H2ON", 4) == 0) return {d + 8, d + std::min<size_t>(end - at, 8 + size_t(be32(d + 4)))};
  return {d, d + (end - at)};
}

// Their own packing: a window of 4 KB that begins filled in, and pairs of place and length into it.
std::vector<uint8_t> h2oWindow(const uint8_t* d, size_t size, size_t want) {
  uint8_t window[4096];
  for (int i = 0; i < 4096; ++i) window[i] = uint8_t(i < 256 ? i : i < 512 ? 511 - i : i < 1536 ? (i - 512) >> 2 : i);
  std::vector<uint8_t> out;
  size_t p = 0, w = 0;
  auto put = [&](uint8_t v) { window[w] = v, w = (w + 1) & 4095, out.push_back(v); };
  while (p < size && out.size() < want) {
    const int c = d[p++];
    if (c & 0xF0) {
      if (p >= size) break;
      size_t o = size_t(c & 15) << 8 | d[p++];
      for (int n = (c >> 4) + 2; n > 0; --n) put(window[o]), o = (o + 1) & 4095;
    } else {
      for (int n = c + 1; n > 0 && p < size; --n) put(d[p++]);
    }
  }
  if (out.size() > want) out.resize(want);
  return out;
}

struct H2oSample { std::vector<float> data; int64_t loopStart = 0, loopEnd = 0; bool loops = false; };

// A sample's file. Tetrisphere's begin with the steps that packed it, a letter each: S the window above, D differences.
bool h2oSample(const H2oArchive& a, int id, uint32_t length, int flags, std::vector<float>& out) {
  std::vector<uint8_t> d = h2oFile(a, a.samples, size_t(id));
  const size_t want = size_t(length) * (flags & 1 ? 2 : 1);
  if (d.empty() || !want) return false;
  const int steps = d[0];
  if (d.size() != want && steps <= 4 && d.size() > size_t(steps) + 5) {
    const std::string letters(d.begin() + 1, d.begin() + 1 + steps);
    d.erase(d.begin(), d.begin() + steps + 5);
    for (const char c : letters) {
      if (c == 'S') d = h2oWindow(d.data(), d.size(), want);
      else if (c == 'D') for (size_t i = 1; i < d.size(); ++i) d[i] = uint8_t(d[i - 1] - d[i]);
      else return false;
    }
  }
  if (d.size() < want - want / 16) return false;
  d.resize(want);
  out.resize(length);
  for (size_t i = 0; i < length; ++i) out[i] = flags & 1 ? float(int16_t(d[i * 2] | d[i * 2 + 1] << 8)) / 32768 : float(int8_t(d[i])) / 128;
  return true;
}

struct H2oSong { int channels = 0; std::vector<uint8_t> events; struct Entry { uint32_t length, start, end; int flags, id; }; std::vector<Entry> samples; };

uint32_t h2oLe32(const uint8_t* p) { return p[0] | p[1] << 8 | p[2] << 16 | uint32_t(p[3]) << 24; }

bool h2oSong(const H2oArchive& a, int number, H2oSong& out) {
  const std::vector<uint8_t> d = h2oFile(a, a.songs, size_t(number));
  if (d.size() < 40 || std::memcmp(d.data(), "DCM1", 4) != 0) return false;
  out.channels = d[4];
  const size_t samples = d[5], packed = h2oLe32(&d[6]), notes = 14 + samples * 16;
  if (out.channels < 1 || out.channels > 32 || !samples || notes + 8 > d.size() || packed + notes > d.size() + 16) return false;
  for (size_t i = 0; i < samples; ++i) {
    const uint8_t* e = &d[14 + i * 16];
    out.samples.push_back({h2oLe32(e), h2oLe32(e + 4), h2oLe32(e + 8), e[12] | e[13] << 8, e[14] | e[15] << 8});
  }
  const size_t size = be32(&d[notes]);
  if (size > (8u << 20)) return false;
  out.events = h2oWindow(&d[notes + 4], d.size() - notes - 4, size);
  return out.events.size() == size && size > 0;
}

} // namespace

// The tables: a count, that many places, the first of them right behind the table. The one whose files are songs, and the
// first after it that has the samples of the first song.
std::shared_ptr<H2oArchive> openH2o(const std::vector<uint8_t>& image) {
  const size_t size = image.size();
  std::vector<H2oArchive::Table> tables;
  for (size_t t = 0; t + 64 < size; t += 2) {
    const uint8_t* d = image.data() + t;
    const size_t n = size_t(d[0] << 8 | d[1]);
    if (n < 8 || be32(d + 2) != 2 + n * 4 || t + 2 + n * 4 > size) continue;
    H2oArchive::Table table{t, 0, {}};
    bool good = true;
    for (size_t i = 0; i < n && good; ++i) table.places.push_back(be32(d + 2 + i * 4)), good = !i || table.places[i] >= table.places[i - 1];
    if (!good || table.places.back() > size - t) continue;
    table.end = t + table.places.back();
    tables.push_back(std::move(table));
    t = tables.back().end & ~size_t(1);
    if (t >= 2) t -= 2;
  }
  auto a = std::make_shared<H2oArchive>();
  a->image = image;
  for (size_t s = 0; s + 1 < tables.size(); ++s) {
    a->songs = tables[s], a->numbers.clear();
    H2oSong song;
    for (size_t i = 0; i + 1 < tables[s].places.size(); ++i) {
      if (tables[s].places[i + 1] == tables[s].places[i]) continue;
      // (From 256 on: sound effects, some of them little pieces of music.)
      if (!h2oSong(*a, int(i), song = {})) { if (a->numbers.empty()) break; continue; }
      a->numbers.push_back(int(i));
    }
    if (a->numbers.empty()) continue;
    if (!h2oSong(*a, a->numbers[0], song = {})) continue;
    for (size_t w = 0; w < tables.size(); ++w) {
      if (w == s) continue;
      a->samples = tables[w];
      std::vector<float> data;
      bool all = true;
      for (const auto& e : song.samples) all = all && h2oSample(*a, e.id, e.length, e.flags, data);
      if (!all) continue;
      a->from = std::min(tables[s].at, tables[w].at);
      a->image = {image.begin() + ptrdiff_t(a->from), image.begin() + ptrdiff_t(std::max(tables[s].end, tables[w].end))};
      return a;
    }
  }
  return nullptr;
}

const std::vector<int>& h2oNumbers(const H2oArchive& a) { return a.numbers; }

std::vector<std::pair<size_t, size_t>> h2oParts(const H2oArchive& a) {
  std::vector<std::pair<size_t, size_t>> parts = {{a.songs.at, a.songs.end}, {a.samples.at, a.samples.end}};
  std::sort(parts.begin(), parts.end());
  return parts;
}

class H2oPlayer final : public TrackerPlayer {
public:
  static constexpr int kRate = 44100;
  H2oPlayer(std::shared_ptr<H2oArchive> archive, int number, int loops, double fadeSeconds) : archive_(std::move(archive)) {
    if (!archive_ || !h2oSong(*archive_, number, song_)) return;
    const uint8_t* file = archive_->image.data() + (archive_->songs.at - archive_->from) + archive_->songs.places[size_t(number)];
    blocks_ = std::memcmp(file, "H2O", 3) == 0;
    for (const auto& e : song_.samples) {
      H2oSample s;
      if (e.length && h2oSample(*archive_, e.id, e.length, e.flags, s.data)) {
        s.loops = (e.flags & 4) && e.end > e.start && e.end <= e.length;
        s.loopStart = e.start, s.loopEnd = e.end;
      }
      samples_.push_back(std::move(s));
    }
    ok_ = true, loops_ = number < 256;
    start();
    int64_t length = 0;
    while (event_ < song_.events.size() && length < int64_t(kRate) * 60 * 30) tick(), length = int64_t(exact_ += next_);
    length_ = length;
    start();
    if (!loops_) stopAt_ = length_ + kRate;
    else if (loops > 0) fadeFrom_ = length_ * loops, fade_ = int64_t(fadeSeconds * kRate), stopAt_ = fadeFrom_ + fade_;
  }
  bool ok() const override { return ok_; }
  int64_t position() const override { return produced_; }
  void measure(int64_t& length, int64_t& loopStart, int64_t& loopEnd) const override {
    length = loops_ ? length_ : length_ + kRate;
    loopStart = loops_ ? 0 : -1, loopEnd = loops_ ? length_ : -1;
  }
  int render(int16_t* stereo, int frames) override {
    if (!ok_) return 0;
    int written = 0;
    while (written < frames && (stopAt_ < 0 || produced_ < stopAt_)) {
      float mix[256 * 2] = {};
      const int n = step(std::min(frames - written, 256), mix);
      for (int i = 0; i < n; ++i) {
        double gain = 11000;
        if (fadeFrom_ >= 0 && fade_ > 0 && produced_ - n + i > fadeFrom_) gain *= std::max(0.0, 1.0 - double(produced_ - n + i - fadeFrom_) / double(fade_));
        for (int c = 0; c < 2; ++c) stereo[(written + i) * 2 + c] = int16_t(std::clamp(mix[i * 2 + c] * gain, -32768.0, 32767.0));
      }
      written += n;
    }
    return written;
  }
  void seek(int64_t sample) override {
    if (!ok_) return;
    if (stopAt_ >= 0) sample = std::min(sample, stopAt_);
    if (sample < produced_) start();
    while (produced_ < sample) step(int(std::min<int64_t>(sample - produced_, 1 << 16)), nullptr);
  }

private:
  struct Voice { const H2oSample* sample = nullptr; double at = 0, pitch = 0; float volume = 0; int pan = 64, chosen = 0; int64_t offset = 0; bool on = false; float left = 0, right = 0; };

  void start() {
    voices_.assign(size_t(song_.channels), {});
    event_ = 0, skip_ = 0, produced_ = 0, exact_ = next_ = left_ = 0, tick_ = kRate * 0.02;
  }
  int byte() { return event_ < song_.events.size() ? song_.events[event_++] : 0; }

  // One line of the song. next_: how long it lasts, in samples.
  void tick() {
    for (Voice& v : voices_) {
      if (skip_) { --skip_; continue; }
      if (event_ >= song_.events.size()) break;
      const int what = byte();
      if (what & 0x80) { skip_ = what & 0x7F; continue; }
      if (what & 0x40) {
        static constexpr int kFrom[4] = {0, 0x4000, 0xC000, 0x1C000};
        const int low = byte(), value = low | byte() << 8, shift = value >> 14;
        v.pitch = double((kFrom[shift] + ((value & 0x3FFF) << shift)) & 0xFFFF) * (14317456.0 / 14318184.0) / kRate;
      }
      if (what & 0x20) v.volume = float(std::max(1, byte())) / 255;
      if (what & 0x10) v.pan = byte() >> 1;
      if (what & 0x08) v.chosen = byte(), v.offset = 0, v.on = false;
      if (what & 0x04) v.offset = int64_t(byte()) << 8;
      if (what & 0x02) {
        v.sample = size_t(v.chosen) < samples_.size() ? &samples_[size_t(v.chosen)] : nullptr;
        v.on = v.sample && !v.sample->data.empty();
        // (Counted in bytes: those with a loop have two for each value.)
        v.at = double(v.on && v.sample->loops ? v.offset / 2 : v.offset);
      }
      if (what & 0x01) {
        const int more = byte();
        if (more & 0x40) if (const int speed = byte()) {
          // As in every tracker. The New Tetris rounds it down to whole blocks of its sound: 16 samples, 36,000 a second.
          tick_ = 2.5 / speed;
          tick_ = (blocks_ ? std::floor(tick_ * 36000 / 16) * 16 / 36000 : tick_) * kRate;
        }
        if (more & 0x20) byte();
      }
    }
    next_ = tick_;
  }

  int step(int frames, float* mix) {
    if (left_ < 1) {
      if (event_ >= song_.events.size()) {
        for (Voice& v : voices_) v.on = false;
        if (loops_) event_ = 0, skip_ = 0;
      }
      if (event_ < song_.events.size()) tick(); else next_ = tick_;
      left_ += next_;
    }
    const int n = std::max(1, std::min(frames, int(left_)));
    for (Voice& v : voices_) {
      const double angle = v.pan * 3.14159265358979 / 254;
      const float left = v.on ? v.volume * float(std::cos(angle)) : 0, right = v.on ? v.volume * float(std::sin(angle)) : 0;
      if (!v.on) { v.left = v.right = 0; continue; }
      const H2oSample& s = *v.sample;
      const double size = double(s.data.size()), end = s.loops ? double(s.loopEnd) : size, period = s.loops ? double(s.loopEnd - s.loopStart) : 0;
      if (!mix) {
        v.at += v.pitch * n;
        if (s.loops && v.at >= end) v.at = double(s.loopStart) + std::fmod(v.at - double(s.loopStart), period);
        else if (v.at >= size) v.on = false;
        v.left = left, v.right = right;
        continue;
      }
      auto value = [&](int64_t i) -> float {
        if (s.loops && i >= s.loopEnd) i = s.loopStart + (i - s.loopStart) % (s.loopEnd - s.loopStart);
        return i >= 0 && i < int64_t(s.data.size()) ? s.data[size_t(i)] : 0;
      };
      for (int i = 0; i < n; ++i) {
        if (s.loops) { while (v.at >= end) v.at -= period; }
        else if (v.at >= size) { v.on = false; break; }
        const int64_t k = int64_t(v.at);
        const float t = float(v.at - double(k)), a = value(k - 1), b = value(k), c = value(k + 1), d = value(k + 2);
        const float x = b + 0.5f * t * (c - a + t * (2 * a - 5 * b + 4 * c - d + t * (3 * (b - c) + d - a)));
        // A new volume in some 5 thousandths of a second, as the console's library does.
        v.left += (left - v.left) * 0.02f, v.right += (right - v.right) * 0.02f;
        mix[i * 2] += x * v.left, mix[i * 2 + 1] += x * v.right;
        v.at += v.pitch;
      }
    }
    left_ -= n, produced_ += n;
    return n;
  }

  std::shared_ptr<H2oArchive> archive_;
  H2oSong song_;
  std::vector<H2oSample> samples_;
  std::vector<Voice> voices_;
  size_t event_ = 0;
  int skip_ = 0;
  bool ok_ = false, loops_ = true, blocks_ = false;
  double tick_ = 0, next_ = 0, left_ = 0, exact_ = 0;
  int64_t produced_ = 0, length_ = 0, stopAt_ = -1, fadeFrom_ = -1, fade_ = 0;
};
