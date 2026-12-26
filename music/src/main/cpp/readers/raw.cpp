// Sound without a header: described by its name, handed to the player with a header made for it.
#include "psadpcm.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace gamemusic {

namespace {

constexpr int64_t kHead = 0x100;

class RawSource : public Source {
public:
  RawSource(std::shared_ptr<Source> file, const RawSound& said) : file_(std::move(file)), sound_(said) {
    if (sound_.lips) {
      uint8_t h[8];
      const int64_t n = file_->read(sound_.offset, h, sizeof h) && std::memcmp(h, "LIP ", 4) == 0 ? int64_t(le32(h + 4)) & ~int64_t(1) : 0;
      if (n >= 8 && n < sound_.size / 2) sound_.offset += n, sound_.size -= n;
    }
    const RawSound& sound = sound_;
    keep_ = sound.period > sound.skip && sound.skip >= 0 && sound.period > 0 ? sound.period - sound.skip : 0;
    const int64_t end = std::min(sound.size, file_->size() - sound.offset);
    if (!keep_) data_ = end;
    else data_ = end / sound.period * keep_ + std::max<int64_t>(0, end % sound.period - sound.skip);
    auto put = [&](size_t at, uint32_t v) {
      for (int i = 0; i < 4; ++i) head_[at + size_t(i)] = uint8_t(v >> (i * 8));
    };
    std::memcpy(head_, "GENH", 4);
    const int64_t samples = std::min<int64_t>(sound.samples(), 0x7FFFFFFF);
    put(0x04, uint32_t(sound.channels));
    put(0x08, uint32_t(sound.channels > 1 ? sound.block : 0));
    put(0x0C, uint32_t(sound.rate));
    put(0x10, sound.loopStart >= 0 ? uint32_t(sound.loopStart) : 0xFFFFFFFFu);
    put(0x14, uint32_t(sound.loopStart >= 0 ? std::min(sound.loopEnd, samples) : samples));
    put(0x18, sound.codec == 's' ? 4 : sound.codec == 'b' ? 3 : sound.codec == 'd' ? 12 : 0);
    put(0x1C, uint32_t(kHead));
    put(0x20, uint32_t(kHead));
    if (sound.codec == 'd') {
      // The coefficients are copied into the header itself, from 0x80 on (32 bytes a channel).
      put(0x24, 0x80);
      put(0x28, sound.channels == 2 ? 0xA0 : 0x20);
      put(0x2C, sound.channels > 1 && sound.block > 0 ? 0 : 2);
      for (int c = 0; c < std::min(sound.channels, 4) && sound.coefAt >= 0; ++c) {
        if (!file_->read(sound.coefAt + int64_t(c) * sound.coefStep, head_ + 0x80 + c * 32, 32)) std::memset(head_ + 0x80 + c * 32, 0, 32);
      }
    }
    put(0x40, uint32_t(samples));
    put(0x50, uint32_t(data_));
  }
  int64_t size() const override { return kHead + data_; }
  bool read(int64_t offset, void* destination, size_t length) override {
    if (!liesIn(offset, length, size())) return false;
    auto* out = static_cast<uint8_t*>(destination);
    if (offset < kHead) {
      const size_t take = size_t(std::min<int64_t>(int64_t(length), kHead - offset));
      std::memcpy(out, head_ + offset, take);
      out += take, offset += int64_t(take), length -= take;
    }
    offset -= kHead;
    if (!keep_) return length == 0 || file_->read(sound_.offset + offset, out, length);
    while (length > 0) {
      const int64_t within = offset % keep_;
      const size_t take = size_t(std::min<int64_t>(int64_t(length), keep_ - within));
      if (!file_->read(sound_.offset + offset / keep_ * sound_.period + sound_.skip + within, out, take)) return false;
      out += take, offset += int64_t(take), length -= take;
    }
    return true;
  }

private:
  std::shared_ptr<Source> file_;
  RawSound sound_;
  int64_t keep_ = 0, data_ = 0;
  uint8_t head_[kHead] = {};
};

// Pieces decoded and laid end to end as plain samples (each piece starts its decoder afresh, so they cannot simply be
// put next to each other as they are).
class JoinedSource : public Source {
public:
  JoinedSource(const std::shared_ptr<Source>& file, const std::vector<RawSound>& pieces) : pieces_(pieces) {
    for (const RawSound& p : pieces_) {
      files_.push_back(std::make_unique<RawSource>(file, p));
      starts_.push_back(frames_);
      frames_ += p.samples() / 28 * 28;
    }
    const RawSound& first = pieces_.front();
    RawSound plain;
    plain.codec = 's', plain.rate = first.rate, plain.channels = first.channels, plain.block = 2;
    plain.size = frames_ * first.channels * 2;
    // The header is made by a source of nothing: only its first bytes are used.
    class Nothing : public Source {
    public:
      explicit Nothing(int64_t size) : size_(size) {}
      int64_t size() const override { return size_; }
      bool read(int64_t, void* out, size_t length) override { return std::memset(out, 0, length), true; }
      int64_t size_;
    };
    RawSource(std::make_shared<Nothing>(plain.size), plain).read(0, head_, sizeof head_);
  }
  int64_t size() const override { return kHead + frames_ * pieces_.front().channels * 2; }
  bool read(int64_t offset, void* destination, size_t length) override {
    if (!liesIn(offset, length, size())) return false;
    std::lock_guard<std::mutex> lock(mutex_);
    auto* out = static_cast<uint8_t*>(destination);
    const int64_t unit = int64_t(pieces_.front().channels) * 2 * 28;  // one frame of every channel
    while (length > 0) {
      if (offset < kHead) {
        const size_t take = size_t(std::min<int64_t>(int64_t(length), kHead - offset));
        std::memcpy(out, head_ + offset, take);
        out += take, offset += int64_t(take), length -= take;
        continue;
      }
      const int64_t frame = (offset - kHead) / unit, within = (offset - kHead) % unit;
      if (frame < from_ || frame >= from_ + int64_t(ready_.size()) / unit) {
        if (!decode(frame)) return false;
      }
      const int64_t in = (frame - from_) * unit + within;
      const size_t take = size_t(std::min<int64_t>(int64_t(length), int64_t(ready_.size()) - in));
      std::memcpy(out, ready_.data() + in, take);
      out += take, offset += int64_t(take), length -= take;
    }
    return true;
  }

private:
  // Decodes a stretch that begins at `frame` (in units of 28 samples).
  bool decode(int64_t frame) {
    size_t piece = pieces_.size() - 1;
    while (piece > 0 && starts_[piece] > frame * 28) --piece;
    const RawSound& p = pieces_[piece];
    const int64_t first = frame - starts_[piece] / 28, all = p.samples() / 28;
    const int64_t count = std::min<int64_t>(512, all - first);
    if (count <= 0) return false;
    const size_t channels = size_t(p.channels);
    // Carrying on where the last stretch ended keeps the decoder's memory; elsewhere a few frames before settle it.
    const bool on = next_ == frame && piece == piece_ && state_.size() == channels * 2;
    const int64_t begin = on ? first : std::max<int64_t>(0, first - 12);
    if (!on) state_.assign(channels * 2, 0);
    ready_.assign(size_t(count) * channels * 56, 0);
    from_ = frame;
    float x[28];
    const int64_t per = channels > 1 && p.block > 0 ? p.block / 16 : all;
    std::vector<uint8_t> raw;
    for (size_t c = 0; c < channels; ++c) {
      for (int64_t f = begin; f < first + count;) {
        const int64_t in = f % per, take = std::min(per - in, first + count - f);
        raw.resize(size_t(take) * 16);
        if (!files_[piece]->read(kHead + (f / per * int64_t(channels) + int64_t(c)) * per * 16 + in * 16, raw.data(), raw.size())) return false;
        for (int64_t k = 0; k < take; ++k, ++f) {
          psDecode(raw.data() + k * 16, x, state_[c * 2], state_[c * 2 + 1]);
          if (f < first) continue;
          for (int i = 0; i < 28; ++i) {
            const int v = std::clamp(int(x[i]), -32768, 32767);
            const size_t to = (size_t(f - first) * 28 + size_t(i)) * channels * 2 + c * 2;
            ready_[to] = uint8_t(v), ready_[to + 1] = uint8_t(v >> 8);
          }
        }
      }
    }
    next_ = frame + count, piece_ = piece;
    return true;
  }

  std::vector<RawSound> pieces_;
  std::vector<std::unique_ptr<RawSource>> files_;
  std::vector<int64_t> starts_;  // in samples
  int64_t frames_ = 0;
  uint8_t head_[kHead] = {};
  std::mutex mutex_;
  std::vector<uint8_t> ready_;
  std::vector<float> state_;
  int64_t from_ = 0, next_ = -1;
  size_t piece_ = 0;
};

// A backing and a voice woven together in 16-bit samples, played mixed (Hitman: Blood Money's Tosca: two stereo frames
// of the 32 kHz backing, then one sample of the 16 kHz singer). Of each `period` bytes the first `skip` are the backing
// (`channels` channels at `rate`), the rest the voice's samples (one channel), spread evenly over the backing's frames.
class WovenSource : public Source {
public:
  WovenSource(std::shared_ptr<Source> file, const RawSound& sound) : file_(std::move(file)), sound_(sound) {
    channels_ = std::max(1, sound.channels);
    frames_ = std::max<int64_t>(1, sound.skip / (channels_ * 2));
    voices_ = std::max<int64_t>(1, (sound.period - sound.skip) / 2);
    units_ = std::min(sound.size, file_->size() - sound.offset) / sound.period;
    RawSound plain;
    plain.codec = 's', plain.rate = sound.rate, plain.channels = channels_, plain.block = 2;
    plain.size = units_ * frames_ * channels_ * 2;
    data_ = plain.size;
    class Nothing : public Source {
    public:
      explicit Nothing(int64_t size) : size_(size) {}
      int64_t size() const override { return size_; }
      bool read(int64_t, void* out, size_t length) override { return std::memset(out, 0, length), true; }
      int64_t size_;
    };
    RawSource(std::make_shared<Nothing>(plain.size), plain).read(0, head_, sizeof head_);
  }
  int64_t size() const override { return kHead + data_; }
  bool read(int64_t offset, void* destination, size_t length) override {
    if (!liesIn(offset, length, size())) return false;
    auto* out = static_cast<uint8_t*>(destination);
    if (offset < kHead) {
      const size_t take = size_t(std::min<int64_t>(int64_t(length), kHead - offset));
      std::memcpy(out, head_ + offset, take);
      out += take, offset += int64_t(take), length -= take;
    }
    if (length == 0) return true;
    offset -= kHead;
    const int64_t frameBytes = int64_t(channels_) * 2, first = offset / frameBytes, last = (offset + int64_t(length) - 1) / frameBytes;
    const int64_t u0 = first / frames_, u1 = std::min(units_ - 1, last / frames_ + 1);  // (one more unit: the voice's next sample)
    std::vector<uint8_t> raw(size_t((u1 - u0 + 1) * sound_.period));
    if (!file_->read(sound_.offset + u0 * sound_.period, raw.data(), raw.size())) return false;
    auto at = [&](int64_t unit, int64_t byte) {
      const uint8_t* p = raw.data() + (unit - u0) * sound_.period + byte;
      return float(int16_t(p[0] | p[1] << 8));
    };
    auto voice = [&](int64_t n) {  // the voice's n-th sample, counted from the first unit read
      const int64_t unit = std::min(u0 + n / voices_, u1);
      return at(unit, sound_.skip + (n % voices_) * 2);
    };
    std::vector<uint8_t> made(size_t((last - first + 1) * frameBytes));
    for (int64_t f = first; f <= last; ++f) {
      const int64_t unit = f / frames_, j = f % frames_;
      // Where the voice is at this frame, between two of its samples.
      const double place = double((unit - u0) * frames_ + j) * double(voices_) / double(frames_);
      const int64_t k = int64_t(place);
      const float v = voice(k) + (voice(k + 1) - voice(k)) * float(place - double(k));
      for (int c = 0; c < channels_; ++c) {
        float x = at(unit, (j * channels_ + c) * 2) + v;
        // Above 90% rounded off rather than cut, so the two together never click.
        const float a = std::fabs(x), knee = 29490.f, room = 32767.f - 29490.f;
        if (a > knee) x = std::copysign(knee + room * std::tanh((a - knee) / room), x);
        const int16_t s = int16_t(x);
        uint8_t* o = made.data() + (f - first) * frameBytes + c * 2;
        o[0] = uint8_t(s), o[1] = uint8_t(uint16_t(s) >> 8);
      }
    }
    std::memcpy(out, made.data() + (offset - first * frameBytes), length);
    return true;
  }

private:
  std::shared_ptr<Source> file_;
  RawSound sound_;
  int channels_ = 1;
  int64_t frames_ = 1, voices_ = 1, units_ = 0, data_ = 0;
  uint8_t head_[kHead] = {};
};

} // namespace

int64_t RawSound::samples() const {
  if (count > 0) return count;
  if (codec == 'w') return period > skip && skip > 0 && channels > 0 ? size / period * (skip / (channels * 2)) : 0;
  int64_t data = size;
  if (period > skip && period > 0 && skip >= 0) data = size / period * (period - skip) + std::max<int64_t>(0, size % period - skip);
  if (channels < 1) return 0;
  // Whole rounds of the channels, and what each has of the last one.
  if (channels > 1 && block > 0) {
    const int64_t round = int64_t(block) * channels;
    data = data / round * block + std::max<int64_t>(0, std::min<int64_t>(block, data % round - int64_t(block) * (channels - 1)));
  }
  return codec == 'p' ? data / 16 * 28 : codec == 'd' ? data / 8 * 14 : data / 2;
}

std::string rawName(const std::string& file, const RawSound& s) {
  char text[192];
  int n = std::snprintf(text, sizeof text, "/@%012lld-%lld~%c%dx%di%d", static_cast<long long>(s.offset), static_cast<long long>(s.size), s.codec, s.rate, s.channels, s.block);
  if (s.period > 0) n += std::snprintf(text + n, sizeof text - size_t(n), "k%lld+%lld", static_cast<long long>(s.period), static_cast<long long>(s.skip));
  if (s.loopStart >= 0) n += std::snprintf(text + n, sizeof text - size_t(n), "l%lld-%lld", static_cast<long long>(s.loopStart), static_cast<long long>(s.loopEnd));
  if (s.count > 0) n += std::snprintf(text + n, sizeof text - size_t(n), "n%lld", static_cast<long long>(s.count));
  if (s.lips) n += std::snprintf(text + n, sizeof text - size_t(n), "h");
  if (s.codec == 'd' && s.coefAt >= 0) std::snprintf(text + n, sizeof text - size_t(n), "c%lld+%d", static_cast<long long>(s.coefAt), s.coefStep);
  return file + text + (s.guessed ? "g.genh" : ".genh");
}

Track rawTrack(const std::string& file, const RawSound& sound, const std::string& title) {
  Track track;
  track.file = rawName(file, sound);
  track.title = title;
  track.sampleRate = sound.rate;
  track.channels = sound.channels;
  track.samples = sound.samples();
  track.loops = sound.loopStart >= 0 && sound.loopEnd > sound.loopStart;
  track.loopStart = std::max<int64_t>(0, sound.loopStart);
  track.loopEnd = sound.loopEnd;
  track.codec = sound.codec == 'p' ? "PlayStation 4-bit ADPCM" : sound.codec == 'd' ? "Nintendo DSP 4-bit ADPCM" : "16-bit PCM";
  return track;
}

bool rawFrom(const std::string& name, RawSound& s) {
  long long at = 0, size = 0, period = 0, skip = 0, from = -1, to = 0;
  int used = 0;
  if (std::sscanf(name.c_str(), "%lld-%lld~%c%dx%di%d%n", &at, &size, &s.codec, &s.rate, &s.channels, &s.block, &used) != 6) return false;
  const char* rest = name.c_str() + used;
  int more = 0;
  if (*rest == 'k' && std::sscanf(rest, "k%lld+%lld%n", &period, &skip, &more) == 2) rest += more;
  if (*rest == 'l' && std::sscanf(rest, "l%lld-%lld%n", &from, &to, &more) == 2) rest += more;
  long long count = 0, coefAt = -1;
  int coefStep = 0;
  if (*rest == 'n' && std::sscanf(rest, "n%lld%n", &count, &more) == 1) rest += more;
  if (*rest == 'h') s.lips = true, ++rest;
  if (*rest == 'c' && std::sscanf(rest, "c%lld+%d", &coefAt, &coefStep) == 2) s.coefAt = coefAt, s.coefStep = coefStep;
  s.count = count;
  if (s.codec == 'd' && (s.coefAt < 0 || s.channels > 4)) return false;
  s.offset = at, s.size = size, s.period = period, s.skip = skip, s.loopStart = from, s.loopEnd = to;
  return at >= 0 && size > 0 && s.rate >= 1000 && s.rate <= 192000 && s.channels >= 1 && s.channels <= 16 && s.block >= 0;
}

std::string joinedName(const std::string& file, const std::vector<RawSound>& pieces) {
  char text[160];
  const RawSound& p = pieces.front();
  std::snprintf(text, sizeof text, "/@join~%dx%di%dk%lld+%lld", p.rate, p.channels, p.block, static_cast<long long>(p.period), static_cast<long long>(p.skip));
  std::string name = file + text;
  for (const RawSound& s : pieces) {
    std::snprintf(text, sizeof text, "~%lld-%lld-%lld", static_cast<long long>(s.offset), static_cast<long long>(s.size), static_cast<long long>(s.samples()));
    name += text;
  }
  return name + ".genh";
}

bool joinedFrom(const std::string& name, std::vector<RawSound>& pieces) {
  RawSound shape;
  long long period = 0, skip = 0;
  int used = 0;
  if (std::sscanf(name.c_str(), "join~%dx%di%dk%lld+%lld%n", &shape.rate, &shape.channels, &shape.block, &period, &skip, &used) != 5) return false;
  if (shape.rate < 1000 || shape.rate > 192000 || shape.channels < 1 || shape.channels > 8 || shape.block < 0) return false;
  shape.period = period, shape.skip = skip;
  for (const char* at = name.c_str() + used; *at == '~';) {
    long long offset = 0, size = 0, count = 0;
    if (std::sscanf(at, "~%lld-%lld-%lld%n", &offset, &size, &count, &used) != 3 || offset < 0 || size <= 0 || count <= 0) return false;
    shape.offset = offset, shape.size = size, shape.count = count;
    pieces.push_back(shape);
    at += used;
  }
  return !pieces.empty();
}

std::shared_ptr<Source> openJoined(const std::shared_ptr<Source>& file, const std::vector<RawSound>& pieces) { return std::make_shared<JoinedSource>(file, pieces); }

Track joinedTrack(const std::string& file, const std::vector<RawSound>& pieces, const std::string& title) {
  Track track = rawTrack(file, pieces.front(), title);
  track.file = joinedName(file, pieces);
  track.samples = 0;
  for (const RawSound& p : pieces) track.samples += p.samples() / 28 * 28;
  return track;
}

std::shared_ptr<Source> openRaw(const std::shared_ptr<Source>& file, const RawSound& sound) {
  if (sound.codec == 'w') return std::make_shared<WovenSource>(file, sound);
  return std::make_shared<RawSource>(file, sound);
}

} // namespace gamemusic
