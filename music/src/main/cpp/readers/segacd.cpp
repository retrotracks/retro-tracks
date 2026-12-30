// Sega CD games' own sound, beside the disc's audio tracks: streams for the console's Ricoh sound chip (RF5C164).
//
// The chip takes 8-bit samples as a sign and a size (0x80 = the other side; 0xFF never stands among them, it is the chip's mark
// for "go back to the loop"), at any speed up to 12,500,000 / 384 = 32,552 a second. Its memory lies on every second address
// only, so some games keep an empty byte before each sample, ready to copy (Lunar: Eternal Blue).
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <mutex>
#include <utility>
#include <vector>

#include "readers.h"
#include "tone.h"

namespace gamemusic {

bool isSegaCd(Container& container) {
  std::lock_guard lock(container.noteLock);
  auto& note = container.notes["is sega cd"];
  if (!note) {
    bool is = false;
    if (const auto image = container.image()) {
      uint8_t head[32] = {};
      if (image->read(0, head, sizeof head))
        for (const char* name : {"SEGADISCSYSTEM", "SEGABOOTDISC", "SEGADISC", "SEGADATADISC"}) is |= !std::memcmp(head, name, std::strlen(name)) || !std::memcmp(head + 16, name, std::min<size_t>(16, std::strlen(name)));
    }
    note = std::make_shared<bool>(is);
  }
  return *std::static_pointer_cast<bool>(note);
}

namespace {

// How a stretch of bytes sounds as the chip's samples (`step` 2: only every second byte, from `from` on).
struct Ricoh {
  double loud = 0;    // of its samples
  double rough = 1;   // how far one sample is from the next, against how far any two are: music 0.05 to 0.3
  double other = 1;   // the same, the bytes read as plain 8-bit samples (the better of both kinds)
  size_t marks = 0;   // 0xFF
};
Ricoh ricoh(const uint8_t* b, size_t n, size_t step, size_t from) {
  Ricoh r;
  struct Sum {
    double x = 0, xx = 0, dd = 0, last = 0;
    size_t n = 0;
    void add(double v) {
      if (n) dd += (v - last) * (v - last);
      x += v, xx += v * v, last = v, ++n;
    }
    double var() const { return n ? xx / double(n) - x / double(n) * x / double(n) : 0; }
    double rough() const { return var() > 0 ? dd / double(n) / (2 * var()) : 1; }
  } own, plain, high;
  for (size_t i = from; i < n; i += step) {
    const uint8_t v = b[i];
    r.marks += v == 0xFF;
    own.add(v & 0x80 ? -double(v & 0x7F) : double(v)), plain.add(double(int8_t(v))), high.add(double(v));
  }
  r.loud = std::sqrt(std::max(0.0, own.var())), r.rough = own.rough(), r.other = std::min(plain.rough(), high.rough());
  return r;
}

} // namespace

// The chip's speeds are steps of 12,500,000 / 384 / 2048.
static int stepSpeed(int step) { return int(std::lround(12500000.0 / 384 / 2048 * step)); }

// What a file's name says of its speed ("RUSTYCAG.22K", "SFEOPEN.P32"), or the usual one. (Sherlock Holmes calls its files
// "OPNMUSIC.20k*8"; in the second volume the same recording is a .22K, and that is how fast it goes. Star Wars Chess has its
// theme in B flat at that speed.)
int chipSpeed(const std::string& path) {
  const std::string kind = lowerCase(path.substr(path.find_last_of("/.") + 1));
  for (const auto& [said, speed] : {std::pair<const char*, int>{"22k", 22050}, {"20k", 22050}, {"16k", 16000}, {"11k", 11025}, {"p32", 32552}, {"m22", 22050}, {"s22", 22050}, {"cdm", 22050}, {"aud", 7995}}) if (kind.rfind(said, 0) == 0) return speed;
  return stepSpeed(0x400);
}

// --- Films ---
// Digital Pictures' films (Night Trap, Make My Video, Slam City; .SGA and other endings): sectors of 2 KB full of packets: what
// it is (A0 to A3, AA: sound; the others: pictures), a number, how long, high byte first, each beginning at an even place. A
// sector that goes on with a packet begins with how many bytes of it there are; in later games every sector begins so, with
// something else in the top four bits, and F1 is no packet but eight bytes before a picture and its sound. A sound packet
// has eight bytes in front, the chip's step in the fifth and sixth, then come samples as the chip takes them. Where the player
// chooses the way (Sewer Shark), several run side by side, told by their numbers.
namespace {
class PacketFilm {
public:
  struct Piece { int64_t first, at, size; };                          // its first sample; where in the file; how many
  struct Voice { int step = 0; int64_t samples = 0; int packets = 0; };
  std::map<int, Voice> voices;  // by their number
  std::vector<Piece> pieces;    // of the one wanted
  bool wrong = false;           // that is no such film
  std::function<void(int number, int step, const uint8_t* samples, int size)> listener;

  PacketFilm(std::shared_ptr<Source> file, int wanted) : file_(std::move(file)), wanted_(wanted) {}

  // Reads on, 128 KB at a time. False: the end.
  bool next() {
    const int64_t take = std::min<int64_t>(64, file_->size() / kSector - sector_);
    if (wrong || take <= 0) return false;
    block_.resize(size_t(take * kSector));
    if (!file_->read(sector_ * kSector, block_.data(), block_.size())) return false;
    for (int64_t s = 0; s < take && !wrong; ++s, ++sector_) sector(&block_[size_t(s * kSector)], sector_ * kSector);
    return true;
  }

private:
  static constexpr int kSector = 2048;
  static bool sound(int kind) { return (kind >= 0xA0 && kind <= 0xA3) || kind == 0xAA; }

  void sector(const uint8_t* b, int64_t at) {
    int p = 0;
    bool fits = true;
    if (b[0] < 0x80) {
      // (As many as there are left, or a whole sector. Anything else is another kind of file, or a film with a scratch.)
      const int n = std::min((b[0] & 15) << 8 | b[1], kSector - 2);
      if (!n && left_) return;  // (an empty one in between, to fill the disc: Sewer Shark; the packet goes on in the next)
      fits = n == std::min(left_, kSector - 2);
      if (fits) samples(at + 2, b + 2, n), left_ -= n;
      else left_ = 0;
      p = 2 + n;
    } else {
      fits = !left_, left_ = 0;
    }
    if (!fits && (sector_ < 32 || ++misfits_ > 40)) wrong = true;
    while (!left_ && !wrong) {
      p += p & 1;
      if (p + 4 > kSector || b[p] < 0x80) break;
      if (b[p] == 0xF1) {
        p += 8;
        continue;
      }
      kind_ = b[p], left_ = b[p + 2] << 8 | b[p + 3];
      if (sound(kind_)) said_ = 0, now_ = b[p + 1];
      p += 4;
      const int n = std::min(left_, kSector - p);
      samples(at + p, b + p, n), left_ -= n, p += n;
    }
  }
  // (Of a packet of sound; a picture's are passed over.)
  void samples(int64_t at, const uint8_t* b, int n) {
    if (!sound(kind_)) return;
    for (; n > 0 && said_ < 8; ++at, ++b, --n, ++said_) {
      if (said_ == 4) step_ = *b << 8;
      if (said_ == 5) step_ |= *b;
      if (said_ < 7) continue;
      Voice& v = voices[now_];
      if (!v.step) v.step = step_;
      ++v.packets;
    }
    if (n <= 0) return;
    Voice& v = voices[now_];
    if (now_ == wanted_) pieces.push_back({v.samples, at, n});
    if (listener) listener(now_, step_, b, n);
    v.samples += n;
  }

  std::shared_ptr<Source> file_;
  std::vector<uint8_t> block_;
  int64_t sector_ = 0;
  int wanted_, kind_ = 0, left_ = 0, misfits_ = 0;  // the packet's kind and how much of it is to come
  int said_ = 0, now_ = 0, step_ = 0;               // a sound's: of its eight bytes; its number; the chip's step
};

// One of its voices as plain signed samples. (Nothing is read before it is wanted: finding the pieces takes a walk through
// all that comes before.)
class PacketFilmSource : public Source {
public:
  PacketFilmSource(std::shared_ptr<Source> file, const RawSound& sound) : file_(file), film_(std::move(file), sound.block), size_(sound.period) {}
  int64_t size() const override { return size_; }
  bool read(int64_t offset, void* destination, size_t length) override {
    if (!liesIn(offset, length, size_)) return false;
    auto* out = static_cast<uint8_t*>(destination);
    std::lock_guard<std::mutex> lock(mutex_);
    const auto& pieces = film_.pieces;
    while (length > 0) {
      while ((pieces.empty() || pieces.back().first + pieces.back().size <= offset) && film_.next()) {}
      auto it = std::upper_bound(pieces.begin(), pieces.end(), offset, [](int64_t s, const PacketFilm::Piece& p) { return s < p.first; });
      if (it == pieces.begin() || offset >= std::prev(it)->first + std::prev(it)->size) return std::memset(out, 0, length), true;
      --it;
      const int64_t from = offset - it->first;
      const size_t take = size_t(std::min<int64_t>(int64_t(length), it->size - from));
      if (!file_->read(it->at + from, out, take)) return false;
      for (size_t i = 0; i < take; ++i) out[i] = out[i] == 0xFF ? 0 : out[i] & 0x80 ? uint8_t(-(out[i] & 0x7F)) : out[i];
      out += take, offset += int64_t(take), length -= take;
    }
    return true;
  }

private:
  std::shared_ptr<Source> file_;
  PacketFilm film_;
  int64_t size_;
  std::mutex mutex_;
};
} // namespace

std::shared_ptr<Source> openPacketFilm(const std::shared_ptr<Source>& file, const RawSound& sound) { return std::make_shared<PacketFilmSource>(file, sound); }

bool packetFilm(Container& disc, const Entry& entry, std::vector<Track>& tracks) {
  const auto file = disc.open(entry);
  uint8_t h[8];
  if (!file || entry.size % 2048 || !file->read(0, h, sizeof h) || (h[0] < 0x80 && ((h[0] & 15) || h[1] || !(h[0] & 0xF0) || h[2] < 0x80))) return false;
  PacketFilm film(file, -1);
  // (Every one of them is walked through from end to end to find its sound, so what it is can be told from all of it.)
  std::map<int, std::pair<SongMeter, uint64_t>> heard;
  film.listener = [&](int number, int step, const uint8_t* b, int n) {
    auto& [meter, print] = heard.try_emplace(number, SongMeter(stepSpeed(step)), 14695981039346656037ull).first->second;
    for (int i = 0; i < n; ++i) meter.add((b[i] == 0xFF ? 0 : b[i] & 0x80 ? -(b[i] & 0x7F) : b[i]) / 128.0f), print = (print ^ b[i]) * 1099511628211ull;
  };
  while (film.next()) if (scanStopped()) return true;
  std::vector<std::pair<int, PacketFilm::Voice>> all;
  for (const auto& v : film.voices) if (v.second.step >= 0x100 && v.second.step <= 0x800 && v.second.packets >= 2) all.push_back(v);
  for (size_t i = 0; i < all.size(); ++i) {
    const auto& [meter, print] = heard.at(all[i].first);
    const double gaps = meter.gaps(), beat = meter.beat(), tone = meter.tone(), seconds = double(all[i].second.samples) / stepSpeed(all[i].second.step);
    // A film kept twice, in a large and a small picture, has the same sound, or nearly.
    struct Known { uint64_t print; int64_t samples; double gaps, beat, tone; };
    {
      std::lock_guard lock(disc.noteLock);
      auto& note = disc.notes["packet films"];
      if (!note) note = std::make_shared<std::vector<Known>>();
      auto& known = *std::static_pointer_cast<std::vector<Known>>(note);
      const Known now{print, all[i].second.samples, gaps, beat, tone};
      if (std::any_of(known.begin(), known.end(), [&](const Known& k) {
            return k.print == now.print || (seconds >= 40 && k.samples == now.samples && std::abs(k.gaps - gaps) < 0.02 && std::abs(k.beat - beat) < 0.05 && std::abs(k.tone - tone) < 0.1);
          })) continue;
      known.push_back(now);
    }
    RawSound sound;
    sound.codec = 'u', sound.size = entry.size, sound.rate = stepSpeed(all[i].second.step), sound.block = all[i].first, sound.period = all[i].second.samples;
    tracks.push_back(rawTrack(entry.path, sound, titled(entry.path) + (all.size() > 1 ? " " + std::to_string(i + 1) : "")));
    // Songs lie among hundreds of scenes. (Measured on 85 discs: the music videos and credits have less than a tenth of gaps, and a
    // beat above 0.15 or notes far out of the noise; with more gaps only a strong beat tells a song. Short ones are left to their notes.)
    const bool song = seconds >= 40 ? (gaps <= 0.1 && beat / 0.12 + (-tone - 0.9) / 0.5 >= 1.5) || (gaps <= 0.3 && beat >= 0.24) : seconds >= 20 && gaps <= 0.25 && beat >= 0.25;
    tracks.back().about = song ? "music/film" : beat >= 0.25 ? "" : "speech/film";
    if (std::getenv("FILMSAY")) std::fprintf(stderr, "FILM\t%s\t%d\t%.1f\t%.3f\t%.3f\t%.3f\t%s\n", entry.path.c_str(), sound.block, seconds, gaps, beat, tone, tracks.back().about.c_str());
  }
  return !all.empty();
}

// Streams with a small header.
bool chipHead(Container& disc, const Entry& entry, std::vector<Track>& tracks) {
  const auto file = disc.open(entry);
  uint8_t h[0x800];
  if (!file || entry.size < 0x1000 || !file->read(0, h, sizeof h)) return false;
  RawSound sound;
  sound.codec = 'm';
  auto listed = [&] {
    tracks.push_back(rawTrack(entry.path, sound, titled(entry.path)));
    return true;
  };
  // Lunar: Eternal Blue: 2 = one channel, 1 = two in turns of 0x800 bytes; where the loop begins (in 0x400 samples) and
  // the last sample; nothing else up to 0x800. An empty byte before every sample.
  if ((be16(h) == 1 || be16(h) == 2) && be32(h + 6) > 0 && std::all_of(h + 0x20, h + sizeof h, [](uint8_t v) { return v == 0; })) {
    const int64_t end = be32(h + 6), from = int64_t(be32(h + 2)) * 0x400;
    sound.channels = be16(h) == 1 ? 2 : 1, sound.offset = 0x800, sound.period = 2, sound.skip = 1, sound.rate = stepSpeed(0x400), sound.block = sound.channels > 1 ? 0x400 : 0;
    sound.size = std::min(entry.size - 0x800, (end * sound.channels * 2 + 0x7FF) / 0x800 * 0x800);
    if (sound.size < 0x1000 || end > entry.size) return false;
    // (Speech goes round as well, in the silence at its end.)
    if (from < end) sound.loopStart = from, sound.loopEnd = std::min(end, sound.samples());
    return listed();
  }
  // Game Arts' .SD4 (Silpheed, Rise of the Dragon, Urusei Yatsura): how long, its last sample, ..., the chip's step.
  if (be32(h) == uint32_t(entry.size - 0x20) && be32(h + 4) < be32(h) && be16(h + 0x10) >= 0x100 && be16(h + 0x10) <= 0x800) {
    sound.offset = 0x20, sound.size = be32(h + 4) + 1, sound.rate = stepSpeed(be16(h + 0x10));
    return listed();
  }
  return false;
}

// For the study (SCDPROBE=1 of the test tool): which files of a disc hold the chip's samples as they are.
void segaCdProbe(Container& disc, const std::function<void(const std::string&)>& say) {
  char line[400];
  for (const Entry& e : disc.files()) {
    if (e.size < 0x8000 || e.path.rfind("CD-DA/", 0) == 0) continue;
    const auto file = disc.open(e);
    if (!file) continue;
    constexpr size_t kTake = 0x1000;
    std::vector<uint8_t> b(kTake);
    const int places = 24;
    int loud = 0, hit = 0, half = 0, marks = 0, empty = 0;
    double rough = 0;
    for (int k = 0; k < places; ++k) {
      const int64_t at = (int64_t(double(e.size - int64_t(kTake)) * (k + 0.5) / places)) & ~int64_t(1);
      if (!file->read(at, b.data(), b.size())) break;
      size_t even = 0, odd = 0;
      for (size_t i = 0; i < kTake; i += 2) even += b[i] == 0, odd += b[i + 1] == 0;
      const bool stuffed = even > kTake / 2 * 99 / 100 && odd < kTake / 2 * 9 / 10;
      const Ricoh r = stuffed ? ricoh(b.data(), kTake, 2, 1) : ricoh(b.data(), kTake, 1, 0);
      if (r.loud < 1.5) { ++empty; continue; }
      ++loud, marks += r.marks > 0;
      if (r.rough < 0.62 * r.other && r.rough < 0.6) ++hit, half += stuffed, rough += r.rough;
    }
    if (hit * 5 < loud * 2 || hit < 3) continue;
    std::snprintf(line, sizeof line, "%10lld %-28s loud %2d hit %2d stuffed %2d marks %2d quiet %2d rough %.3f", static_cast<long long>(e.size), e.path.c_str(), loud, hit, half, marks, empty, rough / hit);
    say(line);
  }
}

} // namespace gamemusic
