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
  RawSource(std::shared_ptr<Source> file, const RawSound& said, const std::shared_ptr<Source>& filters = {}) : file_(std::move(file)), sound_(said) {
    if (sound_.lips) {
      uint8_t h[8];
      const int64_t n = file_->read(sound_.offset, h, sizeof h) && std::memcmp(h, "LIP ", 4) == 0 ? int64_t(le32(h + 4)) & ~int64_t(1) : 0;
      if (n >= 8 && n < sound_.size / 2) sound_.offset += n, sound_.size -= n;
    }
    const RawSound& sound = sound_;
    top_ = sound.period == 0 && sound.skip > 0 && sound.block > sound.skip && sound.channels > 1 ? sound.skip : 0;
    keep_ = sound.period > sound.skip && sound.skip >= 0 && sound.period > 0 ? sound.period - sound.skip : 0;
    const int64_t end = std::min(sound.size, file_->size() - sound.offset);
    woven_ = sound.codec == 'r' ? int(sound.period) : 0;
    if (woven_) keep_ = 0, data_ = end / (int64_t(sound.block) * woven_) * sound.block * sound.channels;
    else if (!keep_) data_ = end;
    else data_ = end / sound.period * keep_ + std::max<int64_t>(0, end % sound.period - sound.skip);
    // The channels' last turn is as short as what is left of them ('h'): the player gets it filled up to a whole one.
    if (sound.codec == 'h' && sound.channels > 1 && sound.block > 0) {
      const int64_t round = int64_t(sound.block) * sound.channels, left = data_ % round;
      if (keep_ && keep_ == sound.block) {
        // (Each turn with something else in front of it, the last one too: The Return of the King on the GameCube.)
        const int64_t each = end % (sound.period * sound.channels) / sound.channels;
        data_ = end / (sound.period * sound.channels) * round;
        if (each > sound.skip) short_ = each - sound.skip, data_ += round;
      } else if (left) {
        short_ = left / sound.channels, data_ += round - left;
      }
    }
    if (top_) {
      const int64_t each = end / sound.channels - top_;
      data_ = (each + sound.block - 1) / sound.block * sound.block * sound.channels;
    }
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
    put(0x18, sound.codec == 's' ? 4 : sound.codec == 'e' ? 5 : sound.codec == 'b' ? 3 : sound.codec == 'd' || sound.codec == 'h' ? 12 : sound.codec == 'a' ? 10 : 0);
    put(0x1C, uint32_t(kHead));
    put(0x20, uint32_t(kHead));
    if (sound.codec == 'd' || sound.codec == 'h') {
      // The coefficients are copied into the header itself, from 0x80 on (32 bytes a channel).
      put(0x24, 0x80);
      put(0x28, sound.channels == 2 ? 0xA0 : 0x20);
      put(0x2C, sound.channels > 1 && sound.block > 0 ? 0 : 2);
      for (int c = 0; c < std::min(sound.channels, 4) && sound.coefAt >= 0; ++c) {
        uint8_t* to = head_ + 0x80 + c * 32;
        if (!(filters ? filters : file_)->read(sound.coefAt + int64_t(c) * sound.coefStep, to, 32)) std::memset(to, 0, 32);
        if (sound.halves) {
          uint8_t as[32];
          std::memcpy(as, to, 32);
          for (int i = 0; i < 16; ++i) std::memcpy(to + i * 2, as + (i / 2 + (i & 1) * 8) * 2, 2);
        }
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
    if (woven_) {
      const int64_t turn = sound_.block, round = turn * woven_;
      while (length > 0) {
        const int64_t side = offset / turn % sound_.channels, inner = offset % turn, track = side ? sound_.skip % 100 : sound_.skip / 100;
        const size_t take = size_t(std::min<int64_t>(int64_t(length), turn - inner));
        if (!file_->read(sound_.offset + offset / (turn * sound_.channels) * round + track * turn + inner, out, take)) return false;
        out += take, offset += int64_t(take), length -= take;
      }
      return true;
    }
    if (top_) {
      // (Each side's sound lies `top_` bytes further back than its turns: what is asked for comes from two turns of the file.)
      const int64_t turn = sound_.block, round = turn * sound_.channels;
      while (length > 0) {
        const int64_t side = offset % round / turn, place = offset / round * turn + offset % turn + top_, inner = place % turn;
        const size_t take = size_t(std::min<int64_t>(int64_t(length), std::min(turn - inner, turn - offset % turn)));
        const int64_t at = place / turn * round + side * turn + inner;
        if (at + int64_t(take) > sound_.size) std::memset(out, 0, take);
        else if (!file_->read(sound_.offset + at, out, take)) return false;
        out += take, offset += int64_t(take), length -= take;
      }
      return true;
    }
    if (short_) {
      const int64_t last = data_ - int64_t(sound_.block) * sound_.channels;
      while (length > 0) {
        if (offset < last) {
          const int64_t inner = keep_ ? offset % keep_ : 0;
          const size_t take = size_t(std::min<int64_t>(int64_t(length), keep_ ? keep_ - inner : last - offset));
          if (!file_->read(sound_.offset + (keep_ ? offset / keep_ * sound_.period + sound_.skip + inner : offset), out, take)) return false;
          out += take, offset += int64_t(take), length -= take;
          continue;
        }
        const int64_t channel = (offset - last) / sound_.block, within = (offset - last) % sound_.block;
        const size_t take = size_t(std::min<int64_t>(int64_t(length), (within < short_ ? short_ : sound_.block) - within));
        if (within >= short_) std::memset(out, 0, take);
        else if (!file_->read(sound_.offset + (keep_ ? last / keep_ * sound_.period + channel * (short_ + sound_.skip) + sound_.skip : last + channel * short_) + within, out, take)) return false;
        out += take, offset += int64_t(take), length -= take;
      }
      return true;
    }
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
  int64_t keep_ = 0, data_ = 0, short_ = 0, top_ = 0;
  int woven_ = 0;
  uint8_t head_[kHead] = {};
};

// PlayStation sound whose left side begins with a shorter turn (Midway's .ms4): given out in even turns of 16 bytes.
class ShortFirstSource : public Source {
public:
  ShortFirstSource(std::shared_ptr<Source> file, const RawSound& s) : file_(std::move(file)), sound_(s) { frames_ = s.samples() / 28; }
  int64_t size() const override { return frames_ * 32; }
  bool read(int64_t offset, void* destination, size_t length) override {
    if (!liesIn(offset, length, size())) return false;
    auto* out = static_cast<uint8_t*>(destination);
    std::vector<uint8_t> side;
    while (length > 0) {
      // Pieces in which neither side comes to the end of a turn.
      const int64_t first = offset / 32 * 16, turn = sound_.block, head = sound_.skip;
      const int64_t left = first < head ? first : head + turn + (first - head) / turn * turn * 2 + (first - head) % turn;
      const int64_t right = head + first / turn * turn * 2 + first % turn;
      const int64_t rest = std::min(first < head ? head - first : turn - (first - head) % turn, turn - first % turn);
      const int64_t n = std::min(rest, (offset % 32 + int64_t(length) + 31) / 32 * 16);
      side.assign(size_t(n) * 2, 0);
      for (int c = 0; c < 2; ++c) {
        const int64_t at = c ? right : left, there = std::min(n, sound_.size - at);
        if (there > 0 && !file_->read(sound_.offset + at, &side[size_t(n * c)], size_t(there))) return false;
      }
      for (int64_t in = offset % 32; in < n * 2 && length > 0; ++in, ++offset, --length) *out++ = side[size_t(in / 32 * 16 + in % 16 + (in % 32 >= 16 ? n : 0))];
    }
    return true;
  }

private:
  std::shared_ptr<Source> file_;
  RawSound sound_;
  int64_t frames_ = 0;
};

// (16-byte frames of sound in a turn of a mixed song.)
int64_t mixedFrames(const RawSound& s) { return (s.block - (s.block + kPsPiece - 1) / kPsPiece * s.skip) / 16 / (s.beside[0] == 's' ? 2 : 1); }

// Several tracks of PlayStation sound woven turn by turn, played together: given out as plain 16-bit stereo.
class MixedSource : public Source {
public:
  MixedSource(std::shared_ptr<Source> file, const RawSound& s) : file_(std::move(file)), sound_(s), tracks_(int(s.period)), frames_(mixedFrames(s)) {
    all_ = s.size / (int64_t(s.block) * tracks_) * frames_;
    state_.assign(size_t(tracks_) * 4, 0);
  }
  int64_t size() const override { return all_ * 28 * 4; }
  bool read(int64_t offset, void* destination, size_t length) override {
    if (!liesIn(offset, length, size())) return false;
    auto* out = static_cast<uint8_t*>(destination);
    while (length > 0) {
      const int64_t frame = offset / 112;
      if ((frame < from_ || frame >= from_ + int64_t(ready_.size()) / 56) && !decode(frame)) return false;
      const int64_t in = offset - from_ * 112;
      const size_t take = size_t(std::min<int64_t>(int64_t(length), int64_t(ready_.size()) * 2 - in));
      std::memcpy(out, reinterpret_cast<const uint8_t*>(ready_.data()) + in, take);
      out += take, offset += int64_t(take), length -= take;
    }
    return true;
  }

private:
  bool decode(int64_t frame) {
    // Pieces of up to 256 frames that don't cross a turn. Going on where the last one ended keeps the decoders' memory;
    // elsewhere some frames before settle it.
    const int64_t piece = (kPsPiece - sound_.skip) / 16, within = frame % frames_;
    const int64_t count = std::min({int64_t(256), frames_ - within, piece - within % piece});
    const int64_t begin = frame == next_ ? frame : std::max<int64_t>(frame - within % piece, frame - 12);
    if (frame != next_) std::fill(state_.begin(), state_.end(), 0.0f);
    std::vector<float> mix(size_t(count) * 56);
    std::vector<uint8_t> raw(size_t(frame + count - begin) * 16);
    float x[28];
    const int sides = sound_.beside[0] == 's' ? 2 : 1;
    for (int c = 0; c < tracks_ * sides; ++c) {
      const char role = sides == 2 ? "lr"[c % 2] : size_t(c) < sound_.beside.size() ? sound_.beside[size_t(c)] : 'c';
      if (role == 'o') continue;
      const int64_t pieces = begin % frames_ / piece;
      const int64_t at = sound_.offset + (begin / frames_ * tracks_ + c / sides) * sound_.block + (pieces * sides + c % sides) * kPsPiece + sound_.skip + begin % frames_ % piece * 16;
      if (!file_->read(at, raw.data(), raw.size())) return false;
      const float left = role == 'l' ? 0.5f : role == 'r' ? 0.0f : 0.35f, right = role == 'r' ? 0.5f : role == 'l' ? 0.0f : 0.35f;
      for (int64_t f = begin; f < frame + count; ++f) {
        psDecode(raw.data() + (f - begin) * 16, x, state_[size_t(c) * 2], state_[size_t(c) * 2 + 1]);
        if (f < frame) continue;
        for (int i = 0; i < 28; ++i) mix[size_t((f - frame) * 28 + i) * 2] += x[i] * left, mix[size_t((f - frame) * 28 + i) * 2 + 1] += x[i] * right;
      }
    }
    ready_.resize(mix.size());
    for (size_t i = 0; i < mix.size(); ++i) ready_[i] = int16_t(std::clamp(mix[i], -32768.0f, 32767.0f));
    from_ = frame, next_ = frame + count;
    return true;
  }

  std::shared_ptr<Source> file_;
  RawSound sound_;
  int tracks_ = 1;
  int64_t frames_ = 1, all_ = 0, from_ = -1, next_ = 0;
  std::vector<float> state_;
  std::vector<int16_t> ready_;
};

// (The tracks of such a song, "m064s100": a letter and the volume in hundredths.)
struct LoudTrack { char kind; float volume; };
bool loudTracks(const RawSound& s, std::vector<LoudTrack>& tracks) {
  int64_t halves = 0;
  for (size_t i = 0; i + 4 <= s.beside.size(); i += 4) {
    const char* p = s.beside.c_str() + i;
    if ((p[0] != 'm' && p[0] != 's') || !std::isdigit(uint8_t(p[1])) || !std::isdigit(uint8_t(p[2])) || !std::isdigit(uint8_t(p[3]))) return false;
    tracks.push_back({p[0], float((p[1] - '0') * 100 + (p[2] - '0') * 10 + p[3] - '0') / 100});
    halves += p[0] == 'm' ? 1 : 4;
  }
  return !tracks.empty() && s.beside.size() % 4 == 0 && halves == s.period * 2 && s.channels == 2 && s.period <= 32 && s.block >= 512 && s.block % 32 == 0 && s.skip >= 0 && s.skip < 4096 && s.skip % 16 == 0;
}

// A song kept as its separate tracks (Guitar Hero): each round holds a turn of each, pairs of sides at the full speed and
// single ones at half of it in turns half as long; each has its volume. Given out mixed, as plain 16-bit stereo.
class LoudSource : public Source {
public:
  LoudSource(std::shared_ptr<Source> file, const RawSound& s) : file_(std::move(file)), sound_(s), units_(s.block / 32) {
    if (!loudTracks(s, tracks_)) return;
    all_ = s.size / (s.period * s.block) * units_;
    for (const LoudTrack& t : tracks_) state_.resize(state_.size() + (t.kind == 'm' ? 1 : 2));
  }
  int64_t size() const override { return all_ * kUnit * 4; }
  bool read(int64_t offset, void* destination, size_t length) override {
    if (!liesIn(offset, length, size())) return false;
    auto* out = static_cast<uint8_t*>(destination);
    while (length > 0) {
      const int64_t unit = offset / (kUnit * 4);
      if ((unit < from_ || unit >= from_ + int64_t(ready_.size()) / (kUnit * 2)) && !decode(unit)) return false;
      const int64_t in = offset - from_ * kUnit * 4;
      const size_t take = size_t(std::min<int64_t>(int64_t(length), int64_t(ready_.size()) * 2 - in));
      std::memcpy(out, reinterpret_cast<const uint8_t*>(ready_.data()) + in, take);
      out += take, offset += int64_t(take), length -= take;
    }
    return true;
  }

private:
  static constexpr int64_t kUnit = 56;  // samples: two frames of a full track, one of a slow one
  struct State { float one = 0, two = 0, past[8] = {}; };
  bool decode(int64_t unit) {
    const int64_t count = std::min<int64_t>(128, units_ - unit % units_);  // (not across a turn)
    const int64_t begin = unit == next_ ? unit : std::max<int64_t>(unit - unit % units_, unit - 8);
    if (unit != next_) std::fill(state_.begin(), state_.end(), State());
    std::vector<float> mix(size_t(count * kUnit * 2));
    std::vector<uint8_t> raw(size_t(unit + count - begin) * 32);
    int64_t at = sound_.offset + begin / units_ * sound_.period * sound_.block;
    size_t side = 0;
    for (const LoudTrack& t : tracks_) {
      const bool slow = t.kind == 'm';
      for (int c = 0; c < (slow ? 1 : 2); ++c, ++side) {
        State& s = state_[side];
        const int64_t bytes = slow ? 16 : 32;
        if (!file_->read(at + begin % units_ * bytes, raw.data(), size_t((unit + count - begin) * bytes))) return false;
        at += slow ? sound_.block / 2 : sound_.block;
        for (int64_t u = begin; u < unit + count; ++u) {
          float x[56];
          for (int64_t f = 0; f < bytes / 16; ++f) {
            // (What stands at a side's very beginning is its head.)
            if ((u * (bytes / 16) + f) * 16 < sound_.skip) std::fill(x + f * 28, x + f * 28 + 28, 0.0f);
            else psDecode(raw.data() + ((u - begin) * bytes + f * 16), x + f * 28, s.one, s.two);
          }
          if (slow) {
            // Twice as many samples: those between are made from the eight around them.
            float y[56];
            for (int i = 0; i < 28; ++i) {
              std::memmove(s.past, s.past + 1, 7 * sizeof(float));
              s.past[7] = x[i];
              const float* p = s.past;
              y[i * 2] = p[3];
              y[i * 2 + 1] = (p[3] + p[4]) * 0.6164f + (p[2] + p[5]) * -0.1561f + (p[1] + p[6]) * 0.0515f + (p[0] + p[7]) * -0.0118f;
            }
            std::memcpy(x, y, sizeof x);
          }
          if (u < unit) continue;
          float* to = &mix[size_t((u - unit) * kUnit * 2)];
          for (int i = 0; i < kUnit; ++i) {
            if (slow || c == 0) to[i * 2] += x[i] * t.volume;
            if (slow || c == 1) to[i * 2 + 1] += x[i] * t.volume;
          }
        }
      }
    }
    ready_.resize(mix.size());
    for (size_t i = 0; i < mix.size(); ++i) ready_[i] = int16_t(std::clamp(mix[i] * kLoud, -32768.0f, 32767.0f));
    from_ = unit, next_ = unit + count;
    return true;
  }

  static constexpr float kLoud = 0.4f;  // (at 1, the loudest songs reach twice what fits)
  std::shared_ptr<Source> file_;
  RawSound sound_;
  std::vector<LoudTrack> tracks_;
  int64_t units_ = 1, all_ = 0, from_ = -1, next_ = 0;
  std::vector<State> state_;
  std::vector<int16_t> ready_;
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

// Square's films (Final Fantasy VIII and IX, Chrono Cross): of every picture's sectors the first two are sound, left and
// right, each with a head in front (`skip`). PlayStation sound, woven here block by block.
class SquareFilmSource : public Source {
public:
  SquareFilmSource(std::shared_ptr<Source> file, const RawSound& sound) : file_(std::move(file)), sound_(sound), blocks_(sound.samples() / 28) {}
  int64_t size() const override { return blocks_ * 32; }
  // The first block of a picture: always as many, or at 48,000 Hz 800 in seven pictures.
  static int64_t first(const RawSound& s, int64_t picture) { return s.block > 0 ? picture * (s.block / 16) : (picture * 800 + 6) / 7; }
  static int64_t pictures(const RawSound& s) { return s.period >= 4096 && s.size >= 4096 ? (s.size - 4096) / s.period + 1 : 0; }
  bool read(int64_t offset, void* destination, size_t length) override {
    if (!liesIn(offset, length, size())) return false;
    auto* out = static_cast<uint8_t*>(destination);
    std::lock_guard<std::mutex> lock(mutex_);
    while (length > 0) {
      const int64_t block = offset / 32;
      int64_t picture = sound_.block > 0 ? block / (sound_.block / 16) : block * 7 / 800;
      while (first(sound_, picture + 1) <= block) ++picture;
      while (picture > 0 && first(sound_, picture) > block) --picture;
      const int64_t from = first(sound_, picture), n = first(sound_, picture + 1) - from;
      if (picture != at_) {
        std::vector<uint8_t> side(size_t(n) * 16);
        woven_.assign(size_t(n) * 32, 0), at_ = -1;
        for (int c = 0; c < 2; ++c) {
          if (!file_->read(sound_.offset + picture * sound_.period + c * 2048 + sound_.skip, side.data(), side.size())) return false;
          for (int64_t b = 0; b < n; ++b) std::memcpy(&woven_[size_t(b * 32 + c * 16)], &side[size_t(b) * 16], 16);
        }
        at_ = picture;
      }
      const int64_t within = offset - from * 32;
      const size_t take = size_t(std::min<int64_t>(int64_t(length), n * 32 - within));
      std::memcpy(out, &woven_[size_t(within)], take);
      out += take, offset += int64_t(take), length -= take;
    }
    return true;
  }

private:
  std::shared_ptr<Source> file_;
  RawSound sound_;
  int64_t blocks_ = 0, at_ = -1;
  std::vector<uint8_t> woven_;
  std::mutex mutex_;
};

} // namespace

int64_t RawSound::samples() const {
  if (count > 0) return count;
  if (codec == 'q') return SquareFilmSource::first(*this, SquareFilmSource::pictures(*this)) * 28;
  if (codec == 'u') return period;
  if (codec == 'w') return period > skip && skip > 0 && channels > 0 ? size / period * (skip / (channels * 2)) : 0;
  int64_t data = size;
  if (codec == 'x') return period > 0 && block > skip ? size / (period * block) * mixedFrames(*this) * 28 : 0;
  if (codec == 'r') return period > 0 && block > 0 ? size / (period * block) * block / 16 * 28 : 0;
  if (codec == 'k') return period > 0 && block > 0 ? size / (period * block) * (block / 16) * 28 : 0;
  if (codec == 'c') {
    if (block < 16 || size <= skip) return 0;
    const int64_t rest = size - skip, rounds = rest / (int64_t(block) * 2), over = rest % (int64_t(block) * 2);
    return std::max(skip + rounds * block + std::max<int64_t>(0, over - block), rounds * block + std::min<int64_t>(block, over)) / 16 * 28;
  }
  if (period > skip && period > 0 && skip >= 0) data = size / period * (period - skip) + std::max<int64_t>(0, size % period - skip);
  if (channels < 1) return 0;
  if (codec == 'y' || codec == 't') return codec == 'y' ? data * 2 : data / 2;  // (the size is one side's)
  if (codec == 'i') return data / 8 * 14;
  if (codec == 'l') return period / 8 * 14;
  // Whole rounds of the channels, and what each has of the last one.
  if (channels > 1 && block > 0) {
    const int64_t round = int64_t(block) * channels;
    data = data / round * block + std::max<int64_t>(0, std::min<int64_t>(block, data % round - int64_t(block) * (channels - 1)));
  }
  if (codec == 'a') return channels > 1 && !block ? data : data * 2;
  if (codec == 's' && channels > 1 && block <= 0) return data / 2 / channels;
  if (codec == 'e' || codec == 'm' || codec == 'z') return channels > 1 && block <= 1 ? data / channels : data;
  if (codec == 'v') return data / 9 * 16;
  return codec == 'p' ? data / 16 * 28 : codec == 'd' || codec == 'h' ? data / 8 * 14 : data / 2;
}

std::string rawName(const std::string& file, const RawSound& s) {
  char text[512];
  int n = std::snprintf(text, sizeof text, "/@%012lld-%lld~%c%dx%di%d", static_cast<long long>(s.offset), static_cast<long long>(s.size), s.codec, s.rate, s.channels, s.block);
  if (s.period > 0 || s.skip > 0) n += std::snprintf(text + n, sizeof text - size_t(n), "k%lld+%lld", static_cast<long long>(s.period), static_cast<long long>(s.skip));
  if (s.loopStart >= 0) n += std::snprintf(text + n, sizeof text - size_t(n), "l%lld-%lld", static_cast<long long>(s.loopStart), static_cast<long long>(s.loopEnd));
  if (s.count > 0) n += std::snprintf(text + n, sizeof text - size_t(n), "n%lld", static_cast<long long>(s.count));
  if (s.lips) n += std::snprintf(text + n, sizeof text - size_t(n), "h");
  if ((s.codec == 'd' || s.codec == 'h' || s.codec == 'i' || s.codec == 'l' || s.codec == 'v') && s.coefAt >= 0) n += std::snprintf(text + n, sizeof text - size_t(n), "c%lld+%d%s", static_cast<long long>(s.coefAt), s.coefStep, s.halves ? "s" : "");
  if (!s.beside.empty()) std::snprintf(text + n, sizeof text - size_t(n), "@%s", s.beside.c_str());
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
  track.codec = sound.codec == 'p' || sound.codec == 'c' || sound.codec == 'q' || sound.codec == 'r' || sound.codec == 'x' || sound.codec == 'k' ? "PlayStation 4-bit ADPCM" : sound.codec == 'd' || sound.codec == 'h' || sound.codec == 'i' || sound.codec == 'l' ? "Nintendo DSP 4-bit ADPCM" : sound.codec == 'a' || sound.codec == 'y' ? "Yamaha AICA 4-bit ADPCM" : sound.codec == 'v' ? "Nintendo 64 4-bit ADPCM" : sound.codec == 'e' || sound.codec == 'm' || sound.codec == 'u' ? "8-bit PCM" : sound.codec == 'z' ? "8-bit mu-law PCM" : "16-bit PCM";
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
  if (*rest == 'c' && std::sscanf(rest, "c%lld+%d%n", &coefAt, &coefStep, &more) == 2) s.coefAt = coefAt, s.coefStep = coefStep, rest += more;
  if (*rest == 's') s.halves = true, ++rest;
  if (*rest == '@') s.beside = std::string(rest + 1, std::strcspn(rest + 1, ".~"));
  if (s.codec == 'x' && !s.beside.empty() && s.beside.back() == 'g') s.beside.pop_back();  // (the mark of a guessed speed)
  s.count = count;
  if ((s.codec == 'd' || s.codec == 'h') && (s.coefAt < 0 || s.channels > 4)) return false;
  if (s.codec == 'i' && (s.coefAt < 0 || s.channels != 2)) return false;
  if (s.codec == 'l' && (s.coefAt < 0 || s.channels != 2 || s.block < 8 || period < 8 || skip < 20000)) return false;
  if (s.codec == 'q' && (s.channels != 2 || (s.block && (s.block < 16 || s.block % 16 || s.block + skip > 2048)) || (!s.block && skip + 1840 > 2048) || period < 4096 || period % 2048 || period > 65536 || size < 4096)) return false;
  if (s.codec == 'r' && (s.channels != 2 || s.block < 16 || s.block % 16 || period < 3 || period > 16 || skip < 0 || skip % 100 >= period || skip / 100 >= period)) return false;
  if (s.codec == 'x' && (s.channels != 2 || s.block < 512 || s.block % 16 || period < 2 || period > 16 || skip < 0 || skip % 16 || skip >= s.block || size < period * s.block)) return false;
  if (s.codec == 'c' && (s.channels != 2 || s.block < 32 || s.block % 16 || period != s.block || skip < 16 || skip % 16 || skip > period || size <= skip)) return false;
  if (s.codec == 'v' && (s.coefAt < 0 || s.channels != 1)) return false;
  if (s.codec == 'u' && (s.channels != 1 || period < 1 || period > size || s.block > 255)) return false;
  s.offset = at, s.size = size, s.period = period, s.skip = skip, s.loopStart = from, s.loopEnd = to;
  if (std::vector<LoudTrack> tracks; s.codec == 'k' && (!loudTracks(s, tracks) || size < period * s.block)) return false;
  return at >= 0 && size > 0 && s.rate >= 1000 && s.rate <= 192000 && s.channels >= 1 && s.channels <= 16 && s.block >= 0;
}

std::string joinedName(const std::string& file, const std::vector<RawSound>& pieces) {
  char text[160];
  const RawSound& p = pieces.front();
  std::snprintf(text, sizeof text, "/@join~%dx%di%dk%lld+%lld", p.rate, p.channels, p.block, static_cast<long long>(p.period), static_cast<long long>(p.codec == 's' ? 2 : p.skip));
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
  // ("0+2": plain 16-bit samples, not PlayStation ADPCM.)
  if (!period && skip == 2) shape.codec = 's', shape.skip = 0;
  for (const char* at = name.c_str() + used; *at == '~';) {
    long long offset = 0, size = 0, count = 0;
    if (std::sscanf(at, "~%lld-%lld-%lld%n", &offset, &size, &count, &used) != 3 || offset < 0 || size <= 0 || count <= 0) return false;
    shape.offset = offset, shape.size = size, shape.count = count;
    pieces.push_back(shape);
    at += used;
  }
  return !pieces.empty();
}

namespace {

// Pieces of plain samples, one after another.
class LaidSource : public Source {
public:
  LaidSource(std::shared_ptr<Source> file, const std::vector<RawSound>& pieces) : file_(std::move(file)) {
    for (const RawSound& p : pieces) {
      const int64_t whole = p.samples() / 28 * 28 * 2 * p.channels;
      if (whole > 0) pieces_.push_back({all_, p.offset}), all_ += whole;
    }
  }
  int64_t size() const override { return all_; }
  bool read(int64_t offset, void* destination, size_t length) override {
    if (!liesIn(offset, length, all_)) return false;
    auto* out = static_cast<uint8_t*>(destination);
    while (length > 0) {
      const auto it = std::prev(std::upper_bound(pieces_.begin(), pieces_.end(), offset, [](int64_t o, const auto& p) { return o < p.first; }));
      const int64_t end = std::next(it) == pieces_.end() ? all_ : std::next(it)->first;
      const size_t take = size_t(std::min<int64_t>(int64_t(length), end - offset));
      if (!file_->read(it->second + offset - it->first, out, take)) return false;
      out += take, offset += int64_t(take), length -= take;
    }
    return true;
  }

private:
  std::shared_ptr<Source> file_;
  std::vector<std::pair<int64_t, int64_t>> pieces_;  // where in the song, where in the file
  int64_t all_ = 0;
};

} // namespace

std::shared_ptr<Source> openJoined(const std::shared_ptr<Source>& file, const std::vector<RawSound>& pieces) {
  if (!pieces.empty() && pieces.front().codec == 's') {
    RawSound plain = pieces.front();
    auto laid = std::make_shared<LaidSource>(file, pieces);
    plain.offset = 0, plain.size = laid->size(), plain.count = 0;
    return plain.size > 0 ? std::make_shared<RawSource>(std::move(laid), plain) : nullptr;
  }
  return std::make_shared<JoinedSource>(file, pieces);
}

Track joinedTrack(const std::string& file, const std::vector<RawSound>& pieces, const std::string& title) {
  Track track = rawTrack(file, pieces.front(), title);
  track.file = joinedName(file, pieces);
  track.samples = 0;
  for (const RawSound& p : pieces) track.samples += p.samples() / 28 * 28;
  return track;
}

namespace {

// Two files, a side each, as one stream whose sides take turns.
class SidesSource : public Source {
public:
  static constexpr int64_t kTurn = 0x400;
  SidesSource(std::shared_ptr<Source> left, std::shared_ptr<Source> right, int64_t offset, int64_t size) : side_{std::move(left), std::move(right)}, offset_(offset), each_(size / kTurn * kTurn) {}
  int64_t size() const override { return each_ * 2; }
  bool read(int64_t offset, void* destination, size_t length) override {
    if (!liesIn(offset, length, size())) return false;
    auto* out = static_cast<uint8_t*>(destination);
    while (length > 0) {
      const int64_t turn = offset / kTurn, within = offset % kTurn;
      const size_t take = size_t(std::min<int64_t>(int64_t(length), kTurn - within));
      if (!side_[turn & 1]->read(offset_ + turn / 2 * kTurn + within, out, take)) return false;
      out += take, offset += int64_t(take), length -= take;
    }
    return true;
  }

private:
  std::shared_ptr<Source> side_[2];
  int64_t offset_, each_;
};

// Two of several layers, each put together again: the left one whole, then the right one.
class LayerSource : public Source {
public:
  LayerSource(std::shared_ptr<Source> file, const RawSound& s) : file_(std::move(file)), at_(s.offset), block_(s.block), each_(s.period), many_(s.skip / 10000), which_{s.skip / 100 % 100, s.skip % 100} {}
  int64_t size() const override { return each_ * 2; }
  bool read(int64_t offset, void* destination, size_t length) override {
    if (!liesIn(offset, length, size())) return false;
    auto* out = static_cast<uint8_t*>(destination);
    while (length > 0) {
      const int64_t p = offset % each_, row = p / block_, within = p % block_, turn = std::min(block_, each_ - row * block_);
      const size_t take = size_t(std::min<int64_t>(int64_t(length), turn - within));
      if (!file_->read(at_ + row * many_ * block_ + which_[offset / each_] * turn + within, out, take)) return false;
      out += take, offset += int64_t(take), length -= take;
    }
    return true;
  }

private:
  std::shared_ptr<Source> file_;
  int64_t at_, block_, each_, many_, which_[2];
};

// The filters of both sides, one after the other.
class FiltersSource : public Source {
public:
  explicit FiltersSource(std::vector<uint8_t> bytes) : bytes_(std::move(bytes)) {}
  int64_t size() const override { return int64_t(bytes_.size()); }
  bool read(int64_t offset, void* destination, size_t length) override {
    if (!liesIn(offset, length, size())) return false;
    std::memcpy(destination, bytes_.data() + offset, length);
    return true;
  }

private:
  std::vector<uint8_t> bytes_;
};

// Dreamcast ADPCM with a sample of both channels in each byte, put into turns of a channel each: vgmstream's header for
// headerless sound plays the first kind as silence.
class NibbleSource : public Source {
public:
  static constexpr int64_t kTurn = 0x400;
  NibbleSource(std::shared_ptr<Source> file, int64_t offset, int64_t size) : file_(std::move(file)), offset_(offset), size_(size / (2 * kTurn) * (2 * kTurn)) {}
  int64_t size() const override { return size_; }
  bool read(int64_t offset, void* destination, size_t length) override {
    if (!liesIn(offset, length, size_)) return false;
    auto* out = static_cast<uint8_t*>(destination);
    uint8_t pairs[2 * kTurn];
    while (length > 0) {
      const int64_t turn = offset / kTurn, within = offset % kTurn;
      const size_t take = size_t(std::min<int64_t>(int64_t(length), kTurn - within));
      if (!file_->read(offset_ + turn / 2 * 2 * kTurn + within * 2, pairs, take * 2)) return false;
      for (size_t i = 0; i < take; ++i) out[i] = turn & 1 ? uint8_t(pairs[2 * i] >> 4 | (pairs[2 * i + 1] & 0xF0)) : uint8_t((pairs[2 * i] & 0x0F) | pairs[2 * i + 1] << 4);
      out += take, offset += int64_t(take), length -= take;
    }
    return true;
  }

private:
  std::shared_ptr<Source> file_;
  int64_t offset_, size_;
};

// The Sega CD's samples, a sign and a size, as plain signed ones. (0xFF is no sample but the chip's mark for going back.)
class SignSource : public Source {
public:
  explicit SignSource(std::shared_ptr<Source> file) : file_(std::move(file)) {}
  int64_t size() const override { return file_->size(); }
  bool read(int64_t offset, void* destination, size_t length) override {
    if (!file_->read(offset, destination, length)) return false;
    auto* b = static_cast<uint8_t*>(destination);
    for (size_t i = 0; i < length; ++i) b[i] = b[i] == 0xFF ? 0 : b[i] & 0x80 ? uint8_t(-(b[i] & 0x7F)) : b[i];
    return true;
  }

private:
  std::shared_ptr<Source> file_;
};

// Telephone sound (mu-law), a byte a sample, as plain 16-bit samples.
class LawSource : public Source {
public:
  explicit LawSource(std::shared_ptr<Source> file) : file_(std::move(file)) {}
  int64_t size() const override { return file_->size() * 2; }
  bool read(int64_t offset, void* destination, size_t length) override {
    const int64_t from = offset / 2, to = (offset + int64_t(length) + 1) / 2;
    std::vector<uint8_t> raw(size_t(to - from));
    if (!file_->read(from, raw.data(), raw.size())) return false;
    auto* out = static_cast<uint8_t*>(destination);
    for (size_t i = 0; i < length; ++i) {
      const int64_t at = offset + int64_t(i);
      const uint8_t u = uint8_t(~raw[size_t(at / 2 - from)]);
      const int value = (((u & 15) * 8 + 132) << (u >> 4 & 7)) - 132, signed_ = u & 0x80 ? -value : value;
      out[i] = uint8_t(at & 1 ? signed_ >> 8 : signed_);
    }
    return true;
  }

private:
  std::shared_ptr<Source> file_;
};

// The Nintendo 64's packed samples: nine bytes hold sixteen values, foretold from the ones before by a code book. Given
// out as plain 16-bit samples. (A cartridge file may have its bytes in another order: its first byte tells.)
class VadpcmSource : public Source {
public:
  VadpcmSource(const std::shared_ptr<Source>& file, const RawSound& s) {
    uint8_t first = 0;
    file->read(0, &first, 1);
    const int64_t turn = first == 0x37 ? 1 : first == 0x40 ? 3 : 0;
    auto take = [&](int64_t at, int64_t size) {
      std::vector<uint8_t> all;
      const int64_t from = at & ~int64_t(3), to = (at + size + 3) & ~int64_t(3);
      if (size <= 0 || size > (32 << 20) || to > file->size()) return all;
      std::vector<uint8_t> raw(size_t(to - from));
      if (!file->read(from, raw.data(), raw.size())) return all;
      all.resize(size_t(size));
      for (int64_t i = 0; i < size; ++i) all[size_t(i)] = raw[size_t((at + i - from) ^ turn)];
      return all;
    };
    const std::vector<uint8_t> head = take(s.coefAt, 8);
    if (head.empty()) return;
    const int order = int(be32(head.data())), predictors = int(be32(head.data() + 4));
    if (order < 1 || order > 8 || predictors < 1 || predictors > 16) return;
    const std::vector<uint8_t> book = take(s.coefAt + 8, int64_t(order) * predictors * 16), data = take(s.offset, s.size / 9 * 9);
    if (book.empty() || data.empty()) return;
    auto coef = [&](int p, int o, int i) { const size_t k = size_t(((p * order) + o) * 8 + i) * 2; return int32_t(int16_t(book[k] << 8 | book[k + 1])); };
    out_.reserve(data.size() / 9 * 32);
    int32_t before[8] = {};  // the last eight values
    for (size_t f = 0; f + 9 <= data.size(); f += 9) {
      const int scale = data[f] >> 4, p = std::min(data[f] & 15, predictors - 1);
      for (int half = 0; half < 2; ++half) {
        int32_t in[8], now[8];
        for (int i = 0; i < 8; ++i) {
          const uint8_t b = data[f + 1 + size_t(half) * 4 + size_t(i / 2)];
          int v = i & 1 ? b & 15 : b >> 4;
          if (v > 7) v -= 16;
          in[i] = v * (1 << scale);
        }
        for (int i = 0; i < 8; ++i) {
          int64_t sum = int64_t(in[i]) << 11;
          for (int o = 0; o < order; ++o) sum += int64_t(coef(p, o, i)) * before[8 - order + o];
          for (int k = 0; k < i; ++k) sum += int64_t(coef(p, order - 1, i - 1 - k)) * in[k];
          now[i] = int32_t(std::max<int64_t>(-32768, std::min<int64_t>(32767, sum >> 11)));
        }
        for (int i = 0; i < 8; ++i) before[i] = now[i], out_.push_back(uint8_t(now[i])), out_.push_back(uint8_t(now[i] >> 8));
      }
    }
  }
  int64_t size() const override { return int64_t(out_.size()); }
  bool read(int64_t offset, void* destination, size_t length) override {
    if (!liesIn(offset, length, size())) return false;
    std::memcpy(destination, out_.data() + offset, length);
    return true;
  }

private:
  std::vector<uint8_t> out_;
};

// A film of Sega's with nothing but sound in it (Myst's songs): pieces of 8- or 16-bit samples, each with all of the left
// side before the right. Given out as plain 16-bit samples, the sides taking turns.
class FilmSource : public Source {
public:
  FilmSource(std::shared_ptr<Source> file) : file_(std::move(file)) {
    uint8_t h[0x40];
    if (!file_->read(0, h, sizeof h)) return;
    const int64_t start = be32(h + 4);
    const uint32_t count = be32(h + 0x3C);
    channels_ = h[0x25], wide_ = h[0x26] == 16 ? 2 : 1;
    if (channels_ < 1 || channels_ > 2 || count > 200000 || 0x40 + int64_t(count) * 16 > start) return;
    std::vector<uint8_t> table(size_t(count) * 16);
    if (count && !file_->read(0x40, table.data(), table.size())) return;
    for (uint32_t i = 0; i < count; ++i) {
      const uint8_t* e = &table[size_t(i) * 16];
      const int64_t at = start + be32(e), size = be32(e + 4);
      if (be32(e + 8) != 0xFFFFFFFFu || at + size > file_->size()) continue;
      const int64_t frames = size / (channels_ * wide_);
      if (frames > 0) pieces_.push_back({frames_, at, frames}), frames_ += frames;
    }
  }
  int64_t size() const override { return frames_ * channels_ * 2; }
  bool read(int64_t offset, void* destination, size_t length) override {
    if (!liesIn(offset, length, size())) return false;
    auto* out = static_cast<uint8_t*>(destination);
    const int64_t each = channels_ * 2;
    std::vector<uint8_t> side[2];
    while (length > 0) {
      const int64_t frame = offset / each;
      auto it = std::upper_bound(pieces_.begin(), pieces_.end(), frame, [](int64_t f, const Piece& p) { return f < p.first; });
      const Piece& p = *--it;
      const int64_t from = frame - p.first, take = std::min(p.frames - from, (int64_t(length) + offset % each + each - 1) / each);
      for (int c = 0; c < channels_; ++c) {
        side[c].resize(size_t(take * wide_));
        if (!file_->read(p.at + (p.frames * c + from) * wide_, side[c].data(), side[c].size())) return false;
      }
      for (int64_t b = offset % each; b < take * each && length > 0; ++b, ++offset, --length) {
        const auto& s = side[b % each / 2];
        const int64_t f = b / each;
        // (Low byte first; an 8-bit sample is the high one.)
        *out++ = wide_ == 2 ? s[size_t(f * 2 + (b & 1 ? 0 : 1))] : b & 1 ? s[size_t(f)] : 0;
      }
    }
    return true;
  }

private:
  struct Piece {
    int64_t first, at, frames;
  };
  std::shared_ptr<Source> file_;
  std::vector<Piece> pieces_;
  int64_t frames_ = 0;
  int channels_ = 1, wide_ = 1;
};

} // namespace

bool filmSound(Source& file, RawSound& sound) {
  uint8_t h[0x40];
  if (!file.read(0, h, sizeof h) || std::memcmp(h, "FILM", 4) || std::memcmp(h + 0x10, "FDSC", 4) || std::memcmp(h + 0x30, "STAB", 4)) return false;
  // (No picture, plain samples.)
  if (be32(h + 0x18) || be32(h + 0x1C) || h[0x25] < 1 || h[0x25] > 2 || (h[0x26] != 8 && h[0x26] != 16) || h[0x27]) return false;
  struct Seen : Source {
    explicit Seen(Source& f) : f_(f) {}
    int64_t size() const override { return f_.size(); }
    bool read(int64_t o, void* d, size_t n) override { return f_.read(o, d, n); }
    Source& f_;
  };
  FilmSource film(std::make_shared<Seen>(file));
  sound = {};
  sound.codec = 'f', sound.size = file.size(), sound.rate = h[0x28] << 8 | h[0x29], sound.channels = h[0x25], sound.block = sound.channels > 1 ? 2 : 0;
  sound.count = film.size() / (2 * sound.channels);
  return sound.count > 0 && sound.rate >= 4000;
}

std::shared_ptr<Source> openRaw(const std::shared_ptr<Source>& file, const RawSound& sound, const std::shared_ptr<Source>& right) {
  if (sound.codec == 'a' && sound.channels == 2 && !sound.block) {
    RawSound turns = sound;
    auto nibbles = std::make_shared<NibbleSource>(file, sound.offset, sound.size);
    turns.offset = 0, turns.block = int(NibbleSource::kTurn), turns.size = nibbles->size();
    return turns.size > 0 ? std::make_shared<RawSource>(std::move(nibbles), turns) : nullptr;
  }
  if (sound.codec == 'y' || sound.codec == 't') {
    if (!right || right->size() < sound.offset + sound.size) return nullptr;
    RawSound both = sound;
    both.codec = sound.codec == 'y' ? 'a' : 's', both.block = int(SidesSource::kTurn), both.channels = 2, both.offset = 0;
    auto sides = std::make_shared<SidesSource>(file, right, sound.offset, sound.size);
    both.size = sides->size();
    return both.size > 0 ? std::make_shared<RawSource>(std::move(sides), both) : nullptr;
  }
  if (sound.codec == 'i') {
    // (Both sides' filters first, then the sides in turns.)
    if (!right || right->size() < sound.offset + sound.size) return nullptr;
    auto filters = std::make_shared<std::vector<uint8_t>>(64);
    if (!file->read(sound.coefAt, filters->data(), 32) || !right->read(sound.coefAt, filters->data() + 32, 32)) return nullptr;
    RawSound both = sound;
    both.codec = 'd', both.block = int(SidesSource::kTurn), both.offset = 0, both.coefAt = 0, both.coefStep = 32;
    auto sides = std::make_shared<SidesSource>(file, right, sound.offset, sound.size);
    both.size = sides->size();
    return both.size > 0 ? std::make_shared<RawSource>(std::move(sides), both, std::make_shared<FiltersSource>(std::move(*filters))) : nullptr;
  }
  if (sound.codec == 'k') {
    RawSound plain = sound;
    auto mixed = std::make_shared<LoudSource>(file, sound);
    plain.codec = 's', plain.offset = 0, plain.size = mixed->size(), plain.block = 2, plain.period = plain.skip = 0, plain.beside.clear();
    return plain.size > 0 ? std::make_shared<RawSource>(std::move(mixed), plain) : nullptr;
  }
  if (sound.codec == 'c') {
    RawSound plain = sound;
    auto even = std::make_shared<ShortFirstSource>(file, sound);
    plain.codec = 'p', plain.offset = 0, plain.size = even->size(), plain.block = 16, plain.period = plain.skip = 0;
    return plain.size > 0 ? std::make_shared<RawSource>(std::move(even), plain) : nullptr;
  }
  if (sound.codec == 'x') {
    RawSound plain = sound;
    auto mixed = std::make_shared<MixedSource>(file, sound);
    plain.codec = 's', plain.offset = 0, plain.size = mixed->size(), plain.block = 2, plain.period = plain.skip = 0, plain.beside.clear();
    return plain.size > 0 ? std::make_shared<RawSource>(std::move(mixed), plain) : nullptr;
  }
  if (sound.beside[0] == '=') {
    std::vector<uint8_t> filters(size_t(sound.channels) * 32);
    for (size_t i = 0; i < filters.size() && i * 2 + 2 < sound.beside.size(); ++i) filters[i] = uint8_t(std::strtoul(sound.beside.substr(1 + i * 2, 2).c_str(), nullptr, 16));
    if (sound.codec != 'l') return std::make_shared<RawSource>(file, sound, std::make_shared<FiltersSource>(std::move(filters)));
    RawSound plain = sound;
    plain.codec = 'd', plain.offset = 0, plain.size = sound.period * 2, plain.block = int(sound.period), plain.period = plain.skip = 0;
    return std::make_shared<RawSource>(std::make_shared<LayerSource>(file, sound), plain, std::make_shared<FiltersSource>(std::move(filters)));
  }
  if (!sound.beside.empty()) return right ? std::make_shared<RawSource>(file, sound, right) : nullptr;
  if (sound.codec == 'v') {
    RawSound plain = sound;
    auto samples = std::make_shared<VadpcmSource>(file, sound);
    plain.codec = 's', plain.offset = 0, plain.size = samples->size(), plain.coefAt = -1;
    return plain.size > 0 ? std::make_shared<RawSource>(std::move(samples), plain) : nullptr;
  }
  if (sound.codec == 'q') {
    RawSound plain = sound;
    auto film = std::make_shared<SquareFilmSource>(file, sound);
    plain.codec = 'p', plain.offset = 0, plain.size = film->size(), plain.block = 16, plain.period = plain.skip = 0;
    return plain.size > 0 ? std::make_shared<RawSource>(std::move(film), plain) : nullptr;
  }
  if (sound.codec == 'm') {
    RawSound plain = sound;
    plain.codec = 'e';
    return std::make_shared<RawSource>(std::make_shared<SignSource>(file), plain);
  }
  if (sound.codec == 'z') {
    RawSound plain = sound;
    plain.codec = 's', plain.offset *= 2, plain.size *= 2, plain.block = std::max(1, plain.block) * 2, plain.period *= 2, plain.skip *= 2;
    return std::make_shared<RawSource>(std::make_shared<LawSource>(file), plain);
  }
  if (sound.codec == 'u') {
    RawSound plain = sound;
    plain.codec = 'e', plain.offset = 0, plain.size = sound.period, plain.block = 0, plain.period = plain.skip = 0;
    return std::make_shared<RawSource>(openPacketFilm(file, sound), plain);
  }
  if (sound.codec == 'w') return std::make_shared<WovenSource>(file, sound);
  if (sound.codec == 'f') {
    RawSound plain = sound;
    auto film = std::make_shared<FilmSource>(file);
    plain.codec = 's', plain.offset = 0, plain.size = film->size();
    return plain.size > 0 ? std::make_shared<RawSource>(std::move(film), plain) : nullptr;
  }
  return std::make_shared<RawSource>(file, sound);
}

} // namespace gamemusic
