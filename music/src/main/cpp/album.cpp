// A game's soundtrack: finds every stream, tells music from sounds, and plays one.
// Grown from emufii's album.cpp (AGPL-3.0); the sorting, the packs and the decoders behind vgmstream are Retro Tracks's.
#include "gamemusic/gba_mp2k.h"
#include "gamemusic/n64_music.h"
#include "gamemusic/saturn_music.h"
#include "gamemusic/loudness.h"
#include "gamemusic/dc_dtpk.h"
#include "gamemusic/dc_msb.h"
#include "gamemusic/nds_sseq.h"
#include "gamemusic/dse.h"
#include "gamemusic/it.h"
#include "gamemusic/xm.h"
#include "gamemusic/dos_songs.h"
#include "gamemusic/nw_seq.h"
#include "gamemusic/jai_seq.h"
#include "gamemusic/musyx.h"
#include "gamemusic/syn_seq.h"
#include "packs/packs.h"
#include "readers/answers.h"
#include "readers/psadpcm.h"
#include "readers/readers.h"
#include "readers/nx_bgm.h"
#include "readers/boards.h"
#include "readers/amiga.h"
#include "readers/dos.h"
#include "readers/arduboy.h"
#include "readers/pico8.h"
#include "readers/solutions.h"
#include "readers/tone.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstring>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <tuple>

extern "C" {
#include "libvgmstream.h"
#include <libavutil/log.h>
// Added to vgmstream by CMakeLists.txt: the format tried first in the next libvgmstream_create, and the last that fitted.
void vgmstream_prefer(int format);
int vgmstream_matched(void);
}

namespace gamemusic {

namespace {

struct FileData {
  Container* container;
  std::shared_ptr<Source> source;
  std::string name;
};

libstreamfile_t* openEntry(Container* container, const Entry& entry);
libstreamfile_t* openSource(Container* container, std::shared_ptr<Source> source, const std::string& name);

// ---- Giving up -----------------------------------------------------------------------------------------------------
// A scan must never hang on one file: Stop is heard inside a file too, and a file that takes far too long is left
// (what was found in it so far is kept). Only the thread that scans is held to this; playing goes on untouched.
std::atomic<bool> gCancel{false};
// Scans given up for good (scanAbandon): a thread that started under an older number never reads again.
std::atomic<uint32_t> gEpoch{0};
thread_local bool tScan = false;
thread_local uint32_t tEpoch = 0;
thread_local std::shared_ptr<std::atomic<bool>> tStop;  // of the look at one game this thread is at (several run at once)
bool toldToStop() {
  return gCancel.load(std::memory_order_relaxed) || tEpoch != gEpoch.load(std::memory_order_relaxed) || (tStop && tStop->load(std::memory_order_relaxed));
}
using Clock = std::chrono::steady_clock;
struct Limit {
  bool on = false;
  double work = 0;    // how far this thread's own working time may go
  Clock::time_point until;
  bool late = false;  // the file in hand ran out of time
  int cut = 0;        // files given up on
};
thread_local Limit tLimit;

bool gaveUp() {
  if (!tLimit.on) return false;
  if (toldToStop()) return true;
  if (tLimit.late) return true;
  if (worked() > tLimit.work || Clock::now() > tLimit.until) {
    tLimit.late = true;
    ++tLimit.cut;
    return true;
  }
  return false;
}

// The time one file may take: three quarters of a minute, and a second more for every 3 MB (a packed disc is slow). It is
// the working time of this thread that counts, as other games may be looked at beside it; by the clock it is six times that.
void allow(int64_t bytes) {
  const int64_t seconds = 45 + std::max<int64_t>(0, bytes) / (3 << 20);
  tLimit.late = false;
  tLimit.work = worked() + double(seconds);
  tLimit.until = Clock::now() + std::chrono::seconds(seconds * 6);
}

int readFile(void* user, uint8_t* destination, int64_t offset, int length) {
  if (gaveUp()) return 0;
  auto* data = static_cast<FileData*>(user);
  const int64_t size = data->source->size();
  if (offset < 0 || offset >= size || length <= 0) return 0;
  const int count = int(std::min<int64_t>(length, size - offset));
  return data->source->read(offset, destination, size_t(count)) ? count : 0;
}

int64_t fileSize(void* user) { return static_cast<FileData*>(user)->source->size(); }
const char* fileName(void* user) { return static_cast<FileData*>(user)->name.c_str(); }

// vgmstream opens companions (headers next to bodies) by name next to the current file.
// Ubisoft's banks name the file their streams are in, not its folder: the nearest of that name.
const Entry* farSibling(Container& container, const std::string& from, const std::string& wanted) {
  const size_t slash = wanted.find_last_of("/\\");
  const std::string name = lowerCase(slash == std::string::npos ? wanted : wanted.substr(slash + 1));
  const size_t dot = name.rfind('.');
  if (dot == std::string::npos || name.size() - dot != 4 || !std::strchr("sl", name[dot + 1]) || !std::strchr("sbm", name[dot + 2]) || !std::isdigit(static_cast<unsigned char>(name[dot + 3]))) return nullptr;
  const Entry* best = nullptr;
  size_t most = 0;
  for (const Entry& e : container.files()) {
    if (e.path.size() < name.size() || lowerCase(e.path.substr(e.path.size() - name.size())) != name) continue;
    if (e.path.size() > name.size() && e.path[e.path.size() - name.size() - 1] != '/') continue;
    size_t same = 0;
    while (same < e.path.size() && same < from.size() && e.path[same] == from[same]) ++same;
    // (Of the languages, English.)
    const std::string path = "/" + lowerCase(e.path);
    same = same * 4 + (path.find("/eng") != std::string::npos ? 2 : 0) + 1;
    if (same > most) most = same, best = &e;
  }
  return best;
}

libstreamfile_t* openSibling(void* user, const char* filename) {
  auto* data = static_cast<FileData*>(user);
  // The same file again (vgmstream reopens it with another buffer): the same bytes, which may be one stream's view.
  if (filename && data->name == filename) return openSource(data->container, data->source, data->name);
  const Entry* entry = data->container && filename ? data->container->find(filename) : nullptr;
  if (!entry && filename && data->container) entry = farSibling(*data->container, data->name, filename);
  return entry ? openEntry(data->container, *entry) : nullptr;
}

void closeFile(libstreamfile_t* file) {
  delete static_cast<FileData*>(file->user_data);
  delete file;
}

libstreamfile_t* openSource(Container* container, std::shared_ptr<Source> source, const std::string& name) {
  if (!source) return nullptr;
  auto* file = new libstreamfile_t{};
  file->user_data = new FileData{container, std::move(source), name};
  file->read = readFile;
  file->get_size = fileSize;
  file->get_name = fileName;
  file->open = openSibling;
  file->close = closeFile;
  return file;
}

// Wii sound in Nintendo's ADPCM with no rate and no name of a format: each channel's coefficients and start values,
// the length, then the sound (Vicious Engine games, their files named by number). Three shapes:
//   .mus  coefficients, start values, length, sound: Alien Syndrome, Ben 10: Alien Force, Army Men;
//   .mus  the same behind four bytes EF: Survivor, Minute to Win It;
//   .str  length, then one or two channels' coefficients and start values, the two taking turns 16 bytes at a time:
//         Ben 10: Omniverse, Despicable Me, Yogi Bear, Jaws: Ultimate Predator, Madagascar 3 and more.
// Standard DSP headers are put in front, so vgmstream reads them as it reads its own.
struct BareDsp {
  int channels = 0, data = 0, interleave = 0;
  int coefs[2] = {}, start[2] = {};  // each channel's coefficients and start values (gain, ps, two samples)
  uint8_t first[2] = {};             // each channel's first frame header
  int64_t perChannel = 0;            // bytes of sound a channel, whole frames
};

std::optional<BareDsp> bareDsp(Source& from, const std::string& path) {
  const std::string kind = extensionOf(path);
  if (kind != "mus" && kind != "str") return std::nullopt;
  uint8_t h[0x80];
  const int64_t size = from.size();
  if (size < 0x800 || !from.read(0, h, sizeof h)) return std::nullopt;
  auto be32 = [&](int at) { return uint32_t(h[at]) << 24 | uint32_t(h[at + 1]) << 16 | uint32_t(h[at + 2]) << 8 | h[at + 3]; };
  BareDsp d;
  if (kind == "mus") {
    const int lead = be32(0) == 0xEFEFEFEFu ? 4 : 0;
    d.channels = 1, d.coefs[0] = lead, d.start[0] = lead + 0x20, d.data = lead + 0x2C;
    if (be32(d.data - 4) != uint32_t(size - d.data)) return std::nullopt;
  } else {
    for (int n = 1; n <= 2 && !d.channels; ++n) if (be32(0) == uint32_t(size - 4 - 0x28 * n)) d.channels = n;
    if (!d.channels) return std::nullopt;
    for (int c = 0; c < d.channels; ++c) d.coefs[c] = 4 + 0x28 * c, d.start[c] = d.coefs[c] + 0x20;
    d.data = 4 + 0x28 * d.channels, d.interleave = d.channels == 2 ? 0x10 : 0;
  }
  d.perChannel = (size - d.data) / d.channels / 8 * 8;
  for (int c = 0; c < d.channels; ++c) {
    const uint8_t* s = h + d.start[c];
    d.first[c] = h[d.data + c * d.interleave];
    // (No gain; the first frame's header, or nothing, as the start; a header that can be one.)
    if (s[0] || s[1] || s[2] || (s[3] && s[3] != d.first[c]) || (d.first[c] >> 4) > 7) return std::nullopt;
  }
  return d;
}

// Nintendo's DSP ADPCM, one channel: frames of 8 bytes, 14 samples each.
void dspDecode(const uint8_t* data, size_t frames, const uint8_t* coefBytes, std::vector<float>& out) {
  int16_t coefs[16];
  for (int i = 0; i < 16; ++i) coefs[i] = int16_t(coefBytes[i * 2] << 8 | coefBytes[i * 2 + 1]);
  int h1 = 0, h2 = 0;
  for (size_t f = 0; f < frames; ++f) {
    const uint8_t* p = data + f * 8;
    const int scale = 1 << (p[0] & 15), c1 = coefs[(p[0] >> 4 & 7) * 2], c2 = coefs[(p[0] >> 4 & 7) * 2 + 1];
    for (int i = 0; i < 14; ++i) {
      int n = i & 1 ? p[1 + i / 2] & 15 : p[1 + i / 2] >> 4;
      if (n >= 8) n -= 16;
      const int s = std::clamp((((n * scale) << 11) + 1024 + c1 * h1 + c2 * h2) >> 11, -32768, 32767);
      out.push_back(float(s) * (1.0f / 32768));
      h2 = h1, h1 = s;
    }
  }
}

// The tempo a song keeps when played at `rate`, 70 to 190 beats a minute, from where its loudness rises (0: too short).
double heardTempo(const std::vector<float>& x, double rate) {
  constexpr size_t kHop = 256;
  std::vector<double> rise;
  double last = -1, mean = 0;
  for (size_t at = 0; at + 2 * kHop < x.size(); at += kHop) {
    double s = 0;
    for (size_t i = at + 1; i < at + 2 * kHop; ++i) s += std::fabs(x[i] - x[i - 1]);
    const double level = std::log1p(s * 32768);
    if (last >= 0) rise.push_back(std::max(0.0, level - last)), mean += rise.back();
    last = level;
  }
  if (rise.size() < 2000) return 0;
  mean /= double(rise.size());
  for (double& r : rise) r -= mean;
  const double fps = rate / kHop;
  std::vector<double> alike(std::min(rise.size(), size_t(fps * 60 / 70 * 16) + 2));
  for (size_t lag = 0; lag < alike.size(); ++lag) {
    double s = 0;
    for (size_t i = 0; i + lag < rise.size(); ++i) s += rise[i] * rise[i + lag];
    alike[lag] = s;
  }
  auto at = [&](double lag) {
    const size_t i = size_t(lag);
    return i + 1 < alike.size() ? alike[i] + (alike[i + 1] - alike[i]) * (lag - double(i)) : alike.back();
  };
  double best = -1e300, tempo = 0;
  for (int t10 = 700; t10 < 1900; ++t10) {
    const double lag = fps * 60 / (t10 / 10.0);
    double s = 0;
    for (int k : {1, 2, 4, 8, 16}) s += at(k * lag);
    if (s > best) best = s, tempo = t10 / 10.0;
  }
  return tempo;
}

// A game's one speed for all its bare DSP sound (each game measured had one), heard from its six longest songs. In tune
// at 32,000 means 32,000 or 48,000, a fifth apart, which tuning can't tell apart; 45 cents off means 44,100. Between the
// first two: music is mostly written at a whole number of beats a minute, so 48,000 where only that speed gives one, in
// every song: triplets are easily heard as two thirds of the beat (Jumper: 113.3 for 170, yet its songs on the PlayStation 2
// are as long as at 32,000). Measured: Ben 10: Omniverse 44,100; Despicable Me, Yogi Bear, Alien
// Syndrome, Survivor 32,000 (Survivor's voices too).
int bareDspRate(Container& container, const std::string& kind) {
  const std::string key = "bare dsp rate " + kind;
  {
    std::lock_guard lock(container.noteLock);
    if (auto known = container.notes.find(key); known != container.notes.end()) return *static_cast<int*>(known->second.get());
  }
  std::vector<const Entry*> longest;
  for (const Entry& e : container.files()) if (e.size >= (600 << 10) && extensionOf(e.path) == kind) longest.push_back(&e);
  std::sort(longest.begin(), longest.end(), [](const Entry* a, const Entry* b) { return a->size > b->size; });
  double side = 0, weight = 0;
  std::vector<std::vector<float>> heard;
  for (const Entry* e : longest) {
    if (heard.size() >= 6) break;
    auto file = container.open(*e);
    const auto d = file ? bareDsp(*file, e->path) : std::nullopt;
    if (!d) continue;
    // Channel 0, up to 1.5 MB of it (about 85 seconds at 32,000).
    const int64_t frames = std::min<int64_t>(d->perChannel / 8, 196608);
    const int64_t span = d->channels == 2 ? frames * 16 : frames * 8;
    std::vector<uint8_t> raw(static_cast<size_t>(span)), one;
    if (!file->read(d->data, raw.data(), raw.size())) continue;
    if (d->channels == 2) {
      one.reserve(size_t(frames * 8));
      for (int64_t at = 0; at + 0x10 <= span; at += 0x20) one.insert(one.end(), raw.begin() + at, raw.begin() + at + 0x10);
    } else {
      one.swap(raw);
    }
    uint8_t coefs[0x20];
    if (!file->read(d->coefs[0], coefs, sizeof coefs)) continue;
    std::vector<float> x;
    x.reserve(size_t(one.size() / 8 * 14));
    dspDecode(one.data(), one.size() / 8, coefs, x);
    const auto [re, im] = heardTuning(x, 32000);
    side += re, weight += std::sqrt(re * re + im * im);
    heard.push_back(std::move(x));
  }
  int rate = 32000;
  if (side < -0.25 && side < -0.5 * weight) {
    rate = 44100;
  } else {
    int wider = 0, plain = 0;
    auto whole = [](double t) { return std::fabs(t - std::round(t)) < 0.15; };
    for (const auto& x : heard) {
      const double t = heardTempo(x, 32000);
      if (std::getenv("LISTENSAY")) std::fprintf(stderr, "bare dsp: %.1f beats a minute at 32,000, %.1f at 48,000\n", t, t * 1.5);
      if (t <= 0) continue;
      if (whole(t)) ++plain;
      else if (whole(t * 1.5) || whole(t * 0.75)) ++wider;
    }
    if (wider >= 5 && !plain) rate = 48000;
  }
  std::lock_guard lock(container.noteLock);
  container.notes[key] = std::make_shared<int>(rate);
  return rate;
}

// The bare DSP sound with its standard headers in front: one of 0x60 bytes a channel.
class HeadedDsp : public Source {
public:
  static std::shared_ptr<Source> of(Container& container, const std::shared_ptr<Source>& from, const std::string& path) {
    const auto d = from ? bareDsp(*from, path) : std::nullopt;
    if (!d) return nullptr;
    uint8_t h[0x80];
    if (!from->read(0, h, sizeof h)) return nullptr;
    auto kept = std::make_shared<HeadedDsp>();
    kept->from_ = from;
    kept->data_ = d->data;
    kept->length_ = d->perChannel * d->channels;
    kept->head_.assign(size_t(0x60 * d->channels), 0);
    const uint32_t frames = uint32_t(d->perChannel / 8), rate = uint32_t(bareDspRate(container, extensionOf(path)));
    for (int c = 0; c < d->channels; ++c) {
      uint8_t* o = kept->head_.data() + 0x60 * c;
      auto put32 = [&](int at, uint32_t v) { o[at] = uint8_t(v >> 24), o[at + 1] = uint8_t(v >> 16), o[at + 2] = uint8_t(v >> 8), o[at + 3] = uint8_t(v); };
      put32(0x00, frames * 14);
      put32(0x04, frames * 16);
      put32(0x08, rate);
      put32(0x14, frames * 16 - 1);
      put32(0x18, 2);
      std::memcpy(o + 0x1C, h + d->coefs[c], 0x20);
      o[0x3F] = d->first[c];
      std::memcpy(o + 0x40, h + d->start[c] + 4, 4);
      o[0x4B] = uint8_t(d->channels);
      o[0x4D] = uint8_t(d->interleave / 8);
    }
    return kept;
  }
  int64_t size() const override { return int64_t(head_.size()) + length_; }
  bool read(int64_t at, void* out, size_t n) override {
    if (!liesIn(at, n, size())) return false;
    auto* o = static_cast<uint8_t*>(out);
    const int64_t head = int64_t(head_.size());
    while (n && at < head) *o++ = head_[size_t(at++)], --n;
    return !n || from_->read(data_ + at - head, o, n);
  }

private:
  std::shared_ptr<Source> from_;
  int data_ = 0;
  int64_t length_ = 0;
  std::vector<uint8_t> head_;
};

libstreamfile_t* openEntry(Container* container, const Entry& entry) {
  auto source = container->open(entry);
  if (!source) return nullptr;
  if (const std::string kind = extensionOf(entry.path); kind == "mus" || kind == "str") {
    if (auto headed = HeadedDsp::of(*container, source, entry.path)) return openSource(container, headed, entry.path + ".mdsp");
  }
  auto* file = new libstreamfile_t{};
  file->user_data = new FileData{container, std::move(source), entry.path};
  file->read = readFile;
  file->get_size = fileSize;
  file->get_name = fileName;
  file->open = openSibling;
  file->close = closeFile;
  return file;
}

libstreamfile_t* openBuffered(Container& container, const Entry& entry) {
  libstreamfile_t* raw = openEntry(&container, entry);
  if (!raw) return nullptr;
  libstreamfile_t* buffered = libstreamfile_open_buffered(raw);
  if (!buffered) libstreamfile_close(raw);
  return buffered;
}

std::string baseName(const std::string& path) {
  const size_t slash = path.find_last_of('/');
  std::string name = slash == std::string::npos ? path : path.substr(slash + 1);
  const size_t dot = name.find_last_of('.');
  return dot == std::string::npos || dot == 0 ? name : name.substr(0, dot);
}

// A name out of a file name: "BGM_TITLE.dspadpcm" reads "BGM TITLE".
std::string tidy(std::string name) {
  if (name.find(' ') == std::string::npos) {
    const size_t dot = name.find('.');
    if (dot != std::string::npos && dot >= 2) name.resize(dot);
  }
  std::string out;
  for (char c : name) {
    if (c == '_') c = ' ';
    if (c == ' ' && (out.empty() || out.back() == ' ')) continue;
    out += c;
  }
  while (!out.empty() && out.back() == ' ') out.pop_back();
  return out.empty() ? name : out;
}

// What most names of a list begin or end with ("BGM TITLE 32k") says nothing: it goes, where a word is left.
void dropCommonWords(std::vector<Track>& tracks) {
  if (tracks.size() < 4) return;
  static const std::set<std::string> keep = {"Track", "Song", "Title", "Disc", "The"};
  for (int round = 0; round < 6; ++round) {
    const bool front = round < 3;
    std::map<std::string, size_t> count;
    auto word = [&](const std::string& title) {
      const size_t space = front ? title.find(' ') : title.rfind(' ');
      return space == std::string::npos ? std::string() : front ? title.substr(0, space) : title.substr(space + 1);
    };
    for (const Track& t : tracks) if (const std::string w = word(t.title); !w.empty() && !keep.count(w)) ++count[w];
    const auto most = std::max_element(count.begin(), count.end(), [](const auto& x, const auto& y) { return x.second < y.second; });
    if (most == count.end() || most->second * 10 < tracks.size() * 7) continue;
    for (Track& t : tracks) {
      if (word(t.title) != most->first) continue;
      const std::string rest = front ? t.title.substr(most->first.size() + 1) : t.title.substr(0, t.title.size() - most->first.size() - 1);
      if (std::count_if(rest.begin(), rest.end(), [](char c) { return std::isalpha(static_cast<unsigned char>(c)); }) >= 2) t.title = rest;
    }
  }
}

std::string folderOf(const std::string& path) { return path.substr(0, path.find_last_of('/') + 1); }

// Left and right kept as two files are played together whichever is opened (vgmstream pairs them): one line for both.
void joinSides(std::vector<Track>& tracks) {
  std::map<std::string, size_t> lefts, rights;
  std::vector<bool> gone(tracks.size());
  for (size_t i = 0; i < tracks.size(); ++i) {
    const Track& t = tracks[i];
    if (t.channels != 2 || t.subsong || t.title.size() < 3) continue;
    const char side = char(std::tolower(static_cast<unsigned char>(t.title.back())));
    if (side != 'l' && side != 'r') continue;
    const std::string key = folderOf(t.file) + lowerCase(t.title.substr(0, t.title.size() - 1)) + "|" + std::to_string(t.samples);
    (side == 'l' ? lefts : rights)[key] = i;
  }
  for (const auto& [key, left] : lefts) {
    const auto right = rights.find(key);
    if (right == rights.end()) continue;
    gone[right->second] = true;
    std::string& title = tracks[left].title;
    title.pop_back();
    while (title.size() > 1 && (title.back() == ' ' || title.back() == '_' || title.back() == '-')) title.pop_back();
  }
  size_t at = 0;
  for (size_t i = 0; i < tracks.size(); ++i) {
    if (gone[i]) continue;
    if (at != i) tracks[at] = std::move(tracks[i]);
    ++at;
  }
  tracks.resize(at);
}

// Two sound files of one channel, found lying behind each other inside a bigger file and equally long to the byte: the
// left and the right side of one song (Crash Bandicoot: The Wrath of Cortex, Max Payne).
double playSeconds(const Track& t);
void joinNeighbours(std::vector<Track>& tracks) {
  struct Part { int64_t offset = 0, size = 0; };
  auto partOf = [](const Track& t, Part& part) {
    const size_t mark = madeUp(t.file);
    long long offset = 0, size = 0;
    if (t.channels != 1 || t.subsong || mark == std::string::npos || !hasSuffix(t.file, ".vag") || t.sampleRate <= 0 || double(t.samples) / t.sampleRate < 12) return false;
    if (std::sscanf(t.file.c_str() + mark, "/@%lld-%lld.", &offset, &size) != 2 || size <= 48 + 4096) return false;
    part = {offset, size};
    return true;
  };
  std::vector<Track> out;
  for (size_t i = 0; i < tracks.size(); ++i) {
    Part a, b;
    if (i + 1 < tracks.size() && partOf(tracks[i], a) && partOf(tracks[i + 1], b) && a.size == b.size && tracks[i].sampleRate == tracks[i + 1].sampleRate && b.offset - a.offset >= a.size &&
        b.offset - a.offset < a.size + 65536 && folderOf(tracks[i].file) == folderOf(tracks[i + 1].file)) {
      const Track& left = tracks[i];
      RawSound sound;
      sound.offset = a.offset + 48, sound.block = int(b.offset - a.offset), sound.size = int64_t(sound.block) + a.size - 48;
      sound.rate = left.sampleRate, sound.channels = 2, sound.count = left.samples, sound.guessed = true;
      if (left.loops) sound.loopStart = left.loopStart, sound.loopEnd = left.loopEnd;
      std::string title = left.title;
      const std::string& other = tracks[i + 1].title;
      // ("theme_L" and "theme_R")
      if (title.size() > 2 && title.size() == other.size() && title != other && title.substr(0, title.size() - 1) == other.substr(0, other.size() - 1)) title.pop_back();
      while (title.size() > 1 && std::strchr(" _-.", title.back())) title.pop_back();
      out.push_back(rawTrack(left.file.substr(0, madeUp(left.file)), sound, title));
      out.back().play = playSeconds(out.back());
      ++i;
      continue;
    }
    out.push_back(std::move(tracks[i]));
  }
  tracks = std::move(out);
}

// The same thing in five languages: English stays.
void oneLanguage(std::vector<Track>& tracks) {
  static const std::map<std::string, int> tongues = {
      {"english", 1}, {"eng", 1}, {"en", 1}, {"us", 1}, {"usa", 1}, {"uk", 2}, {"french", 3}, {"fre", 3}, {"fra", 3}, {"fr", 3}, {"german", 4}, {"ger", 4}, {"deu", 4}, {"de", 4},
      {"spanish", 5}, {"spa", 5}, {"esp", 5}, {"es", 5}, {"sp", 5}, {"italian", 6}, {"ita", 6}, {"it", 6}, {"japanese", 7}, {"jap", 7}, {"jpn", 7}, {"jp", 7}, {"dutch", 8}, {"nl", 8}, {"portuguese", 9}, {"pt", 9}};
  std::map<std::string, std::pair<int, size_t>> first;
  std::vector<bool> gone(tracks.size());
  for (size_t i = 0; i < tracks.size(); ++i) {
    // The path with the language taken out.
    std::string rest, word;
    int tongue = 0;
    for (const char c : lowerCase(tracks[i].file) + "/") {
      if (c != '/' && c != '_' && c != '.') {
        word += c;
        continue;
      }
      const auto known = tongues.find(word);
      if (known != tongues.end()) tongue = known->second, word = "*";
      rest += word + c, word.clear();
    }
    if (!tongue) continue;
    const auto [at, fresh] = first.try_emplace(rest + "#" + std::to_string(tracks[i].subsong), tongue, i);
    if (fresh) continue;
    if (tongue < at->second.first) gone[at->second.second] = true, at->second = {tongue, i};
    else if (tongue > at->second.first) gone[i] = true;
  }
  size_t at = 0;
  for (size_t i = 0; i < tracks.size(); ++i) {
    if (gone[i]) continue;
    if (at != i) tracks[at] = std::move(tracks[i]);
    ++at;
  }
  tracks.resize(at);
}

// "MUSIC" in every level's folder: the folder says which.
void tellApart(std::vector<Track>& tracks) {
  std::map<std::string, std::vector<size_t>> same;
  for (size_t i = 0; i < tracks.size(); ++i) if (!tracks[i].subsong) same[lowerCase(tracks[i].title)].push_back(i);
  for (const auto& [title, all] : same) {
    if (all.size() < 2) continue;
    std::vector<std::vector<std::string>> parts;
    size_t least = 99;
    for (size_t i : all) {
      std::vector<std::string> one;
      const std::string folder = folderOf(tracks[i].file);
      for (size_t at = 0, end; (end = folder.find('/', at)) != std::string::npos; at = end + 1) one.push_back(folder.substr(at, end - at));
      least = std::min(least, one.size());
      parts.push_back(std::move(one));
    }
    for (size_t k = least; k-- > 0;) {
      std::set<std::string> names;
      for (const auto& one : parts) names.insert(one[k]);
      if (names.size() * 2 <= all.size()) continue;
      for (size_t n = 0; n < all.size(); ++n) {
        std::string name = parts[n][k];
        std::replace(name.begin(), name.end(), '_', '-');
        if (name.empty() || name[0] == '@') continue;
        if (const size_t dot = name.rfind('.'); dot != std::string::npos && dot > 0 && name.size() - dot <= 5) name.resize(dot);
        tracks[all[n]].title += " (" + name + ")";
      }
      break;
    }
  }
}

// --- Music or a sound? -------------------------------------------------------------------------------------------

// The words of a path: letters run together, split at digits, signs and capitals.
std::vector<std::string> words(const std::string& path) {
  std::vector<std::string> out;
  std::string word;
  char last = 0;
  for (char c : path) {
    const bool letter = std::isalpha(static_cast<unsigned char>(c));
    const bool upper = std::isupper(static_cast<unsigned char>(c));
    if ((!letter || (upper && std::islower(static_cast<unsigned char>(last)))) && !word.empty()) out.push_back(word), word.clear();
    if (letter) word += char(std::tolower(static_cast<unsigned char>(c)));
    last = c;
  }
  if (!word.empty()) out.push_back(word);
  return out;
}

enum class Hint { None, Music, Sound };

Hint hintOf(const std::string& path) {
  // (The Retro Engine's pack hides its files' names. Its only Ogg files are the tunes: Data/Music, Sonic Mania.)
  if (const size_t mark = path.find("/@"); mark != std::string::npos && mark >= 5 && (path.compare(mark - 5, 5, ".rsdk") == 0 || path.compare(mark - 5, 5, ".RSDK") == 0) && hasSuffix(path, ".ogg")) return Hint::Music;
  // (Eurocom calls every sound file ".sfx"; what its archive says is a song lies in the folder "music".)
  if (const size_t mark = path.find(".000/"), end = mark == std::string::npos ? mark : path.find(".sfx", mark); end != std::string::npos)
    return path.compare(mark + 5, 6, "music/") == 0 ? Hint::Music : hintOf(path.substr(mark + 5, end - mark - 5));
  static const std::set<std::string> music = {"bgm", "bgms", "bgmdata", "music", "musics", "mus", "song", "songs", "ost", "soundtrack", "theme", "strbgm", "muzik", "musik", "musica", "jukebox", "da",
      // (Short tunes are music too.)
      "jingle", "jingles", "jgl", "fanfare", "fanfares", "melody", "melodies", "tune", "tunes"};
  static const std::set<std::string> sound = {
      "se", "sfx", "fx", "voice", "voices", "vo", "vox", "vce", "voi", "dialog", "dialogue", "dlg", "speech", "talk", "narration", "narrator", "commentary", "comment", "announce", "announcer", "scream",
      "env", "amb", "ambient", "ambience", "ambiance", "ambi", "atmos", "atmo", "wind", "rain", "noise", "engine", "crowd", "dummy", "silent", "silence", "null",
      "bootsound", "movie", "movies", "fmv", "cutscene", "cutscenes", "video", "effects", "effect",
      // (What is kept once a language is talk.)
      "english", "french", "german", "spanish", "italian", "japanese", "eng", "fre", "ger", "spa", "ita", "jap"};
  // The name itself counts for more than the folders around it.
  const size_t slash = path.find_last_of('/');
  Hint folders = Hint::None;
  if (slash != std::string::npos) {
    for (const auto& w : words(path.substr(0, slash))) {
      if (sound.count(w)) folders = Hint::Sound;
      else if (music.count(w)) folders = Hint::Music;
    }
  }
  Hint own = Hint::None;
  bool strong = false;  // ("noise" alone doesn't outweigh a music folder: Hitman: Blood Money's song "White Noise")
  const std::string name = slash == std::string::npos ? path : path.substr(slash + 1);
  for (const auto& w : words(name)) {
    // ("BGMA0", "BGMAB": numbers that count on with letters.)
    if (music.count(w) || (w.size() <= 5 && w.rfind("bgm", 0) == 0)) return Hint::Music;
    if (sound.count(w)) own = Hint::Sound, strong = strong || w != "noise";
  }
  if (own == Hint::Sound && !strong && folders == Hint::Music) return Hint::Music;
  // ("m_title", "m_level_castle": how WayForward and Yacht Club Games call their songs.)
  if (own == Hint::None && name.size() > 5 && name[0] == 'm' && (name[1] == '_' || name[1] == ' ')) return Hint::Music;
  return own != Hint::None ? own : folders;
}

// Kept with the voices or the films: whatever it is, it is not the game's music.
bool talky(const std::string& path) {
  static const std::set<std::string> talk = {"voice", "voices", "vo", "vox", "vce", "voi", "dialog", "dialogue", "dlg", "speech", "talk", "narration", "narrator", "commentary", "comment",
      "movie", "movies", "fmv", "cutscene", "cutscenes", "video", "english", "french", "german", "spanish", "italian", "japanese", "eng", "fre", "ger", "spa", "ita", "jap"};
  for (const auto& w : words(path)) if (talk.count(w)) return true;
  return false;
}

double playSeconds(const Track& t) {
  if (t.sampleRate <= 0) return 0;
  return t.loops ? double(t.loopEnd + (t.loopEnd - t.loopStart)) / t.sampleRate + 8 : double(t.samples) / t.sampleRate;
}

// What the opening of a track sounds like.
struct Heard {
  bool silent = true;   // or nothing but noise: a format read wrongly
  float gain = 1;
  double pauses = 0;  // share of tenths of a second far below the usual level: talk is full of them
  double sides = 0;   // how much the two channels differ
  double tone = 0;    // ToneMeter
  double strike = 0;  // how sharply its middle or high sounds rise, in dB: wind and engines under 5, anything with a beat above
};

constexpr double kTargetLufs = -16;
constexpr int kMaxSubsongs = 2000;
constexpr int kMaxSounds = 2500;

// Is a short sound a tune? Its strongest note is followed: a tune holds several different ones, each for a moment at the
// same height. Speech slides, a beep holds one, a crash none.
class NoteMeter {
public:
  explicit NoteMeter(int rate) : rate_(rate) {
    while (size_ < 8192 && size_ < rate * 0.07) size_ *= 2;
    hop_ = std::max(1, rate * 3 / 100);
    ring_.resize(size_t(size_)), turn_.resize(size_t(size_ / 2)), window_.resize(size_t(size_)), place_.resize(size_t(size_));
    for (int i = 0; i < size_ / 2; ++i) turn_[size_t(i)] = std::polar(1.0f, float(-2 * M_PI * i / size_));
    for (int i = 0; i < size_; ++i) window_[size_t(i)] = float(0.5 - 0.5 * std::cos(2 * M_PI * i / size_)), place_[size_t(i)] = i ? place_[size_t(i / 2)] / 2 + (i & 1) * size_ / 2 : 0;
  }
  void add(float value) {
    ring_[size_t(at_)] = value, at_ = (at_ + 1) % size_, ++seen_;
    if (seen_ >= size_ && (seen_ - size_) % hop_ == 0) measure();
  }
  int notes() { end(); return int(kept_.size()); }
  float held() const { return loud_ ? float(inNotes_) / float(loud_) : 0; }

private:
  static constexpr int kLong = 4;  // steps of 30 ms a note is held at least
  void end() {
    if (run_ >= kLong) kept_.insert(int(std::lround(pitch_ / run_))), inNotes_ += run_;
    run_ = 0, pitch_ = 0;
  }
  void measure() {
    std::vector<std::complex<float>> f(static_cast<size_t>(size_));
    double loud = 0;
    for (int i = 0; i < size_; ++i) {
      const float v = ring_[size_t((at_ + i) % size_)];
      loud += double(v) * v, f[size_t(place_[size_t(i)])] = v * window_[size_t(i)];
    }
    loud = std::sqrt(loud / size_);
    most_ = std::max(most_, loud);
    if (loud < 0.002 || loud < most_ * 0.03) return end();
    ++loud_;
    for (int half = 1; half < size_; half *= 2)
      for (int from = 0; from < size_; from += half * 2)
        for (int i = 0; i < half; ++i) {
          const auto a = f[size_t(from + i)], b = f[size_t(from + i + half)] * turn_[size_t(i * (size_ / 2 / half))];
          f[size_t(from + i)] = a + b, f[size_t(from + i + half)] = a - b;
        }
    const double step = double(rate_) / size_;
    const int low = std::max(2, int(90 / step)), high = std::min(size_ / 2 - 3, int(5000 / step));
    double all = 1e-12, top = 0;
    int best = 0;
    for (int i = low; i <= high; ++i) {
      const double p = std::norm(f[size_t(i)]);
      all += p;
      if (p > top) top = p, best = i;
    }
    if (!best) return end();
    double around = 0;
    for (int i = best - 2; i <= best + 2; ++i) around += std::norm(f[size_t(i)]);
    if (around < all * 0.18) return end();
    const double l = std::log(std::norm(f[size_t(best - 1)]) + 1e-12), m = std::log(top + 1e-12), r = std::log(std::norm(f[size_t(best + 1)]) + 1e-12);
    const double at = best + (l - 2 * m + r != 0 ? 0.5 * (l - r) / (l - 2 * m + r) : 0);
    const double pitch = 12 * std::log2(at * step / 440);
    if (run_ && std::fabs(pitch - pitch_ / run_) > 0.45) end();
    pitch_ += pitch, ++run_;
  }
  int rate_, size_ = 256, hop_ = 1, at_ = 0, run_ = 0, loud_ = 0, inNotes_ = 0;
  int64_t seen_ = 0;
  double pitch_ = 0, most_ = 0;
  std::set<int> kept_;
  std::vector<float> ring_, window_;
  std::vector<std::complex<float>> turn_;
  std::vector<int> place_;
};

// While a scan only listens for a moment, a song may leave out what costs much and says little: the Dreamcast's echoes.
thread_local int tListening = 0;
struct Listening {
  Listening() { ++tListening; }
  ~Listening() { --tListening; }
};

void countNotes(Container& container, Track& track) {
  const Listening here;
  Player player(container, track, false);
  if (!player.ok()) return;
  NoteMeter meter(player.sampleRate());
  std::vector<int16_t> block(2 * 4096);
  for (int64_t left = int64_t(player.sampleRate()) * 12; left > 0;) {
    const int frames = player.render(block.data(), int(std::min<int64_t>(4096, left)));
    if (frames <= 0) break;
    for (int i = 0; i < frames; ++i) meter.add((block[size_t(i) * 2] + block[size_t(i) * 2 + 1]) / 65536.0f);
    left -= frames;
  }
  track.notes = meter.notes(), track.held = meter.held();
}

// A sound that is a short tune after all: a fanfare, "level clear", a song on the ocarina. What was written as notes has
// only to hold a few of them; a recording has to look like music more (voices are in one channel, and slide).
bool isTune(const Track& t, bool written, bool named) {
  if (written) return t.play >= 2.5 && ((t.notes >= 3 && t.held >= 0.5f) || (t.notes >= 5 && t.held >= 0.3f));
  if (named) return t.play >= 2 && ((t.notes >= 3 && t.held >= 0.4f) || (t.notes >= 5 && t.held >= 0.25f));
  if (t.channels >= 2) return t.play >= 4 && ((t.notes >= 3 && t.held >= 0.85f) || (t.notes >= 5 && t.held >= 0.28f));
  return t.play >= 5 && t.notes >= 6 && t.held >= 0.6f;
}

Heard listen(Container& container, const Track& track, int seconds) {
  Heard heard;
  const Listening here;
  Player player(container, track, false);
  if (!player.ok()) return heard;
  LoudnessMeter meter(player.sampleRate());
  std::vector<int16_t> block(2 * 4096);
  std::vector<double> levels;
  const int slice = std::max(1, player.sampleRate() / 10);
  double sum = 0, wide = 0, whole = 0, near = 0, last = 0;
  int in = 0;
  ToneMeter tone;
  // (Under 300 Hz and above 3000 Hz are parted off by the simplest of filters; slices of a fortieth of a second.)
  const double deep = 1 - std::exp(-6.283185307 * 300 / player.sampleRate()), keen = 1 - std::exp(-6.283185307 * 3000 / player.sampleRate());
  const int bit = std::max(1, player.sampleRate() / 40);
  double low = 0, most = 0, middle = 0, high = 0;
  int within = 0;
  std::vector<float> middles, highs;
  for (int64_t left = int64_t(player.sampleRate()) * seconds; left > 0;) {
    const int frames = player.render(block.data(), int(std::min<int64_t>(4096, left)));
    if (frames <= 0) break;
    meter.add(block.data(), frames);
    for (int i = 0; i < frames; ++i) {
      const double v = (double(block[size_t(i) * 2]) + block[size_t(i) * 2 + 1]) * 0.5;
      low += deep * (v - low), most += keen * (v - most);
      middle += (most - low) * (most - low), high += (v - most) * (v - most);
      if (++within == bit) middles.push_back(float(10 * std::log10(middle / bit + 20))), highs.push_back(float(10 * std::log10(high / bit + 20))), middle = high = 0, within = 0;
    }
    for (int i = 0; i < frames; ++i) {
      const double l = block[size_t(i) * 2] / 32768.0, r = block[size_t(i) * 2 + 1] / 32768.0;
      sum += l * l + r * r;
      tone.add(float(l + r) * 0.5f);
      wide += (l - r) * (l - r), whole += l * l + r * r;
      near += (l - last) * (l - last), last = l;
      if (++in == slice) levels.push_back(std::sqrt(sum / slice)), sum = 0, in = 0;
    }
    left -= frames;
  }
  const double lufs = meter.lufs();
  if (std::isnan(lufs) || lufs < -60 || meter.peak() < 0.003) return heard;
  // In music one sample is close to the next; in noise it is not.
  if (near > whole * 0.5 * 1.7) return heard;
  // (A cartridge's "song" that is one tick in a long silence is none.)
  if (chipSongPath(track.file) && levels.size() > 100 && std::count_if(levels.begin(), levels.end(), [](double v) { return v > 0.0016; }) * 20 < long(levels.size())) return heard;
  heard.silent = false;
  heard.tone = tone.value();
  for (const std::vector<float>* band : {&middles, &highs}) {
    std::vector<float> rises;
    for (size_t i = 2; i < band->size(); ++i) rises.push_back((*band)[i] - (*band)[i - 2]);
    if (rises.size() < 20) continue;
    const auto at = rises.begin() + long(rises.size() * 97 / 100);
    std::nth_element(rises.begin(), at, rises.end());
    heard.strike = std::max(heard.strike, double(*at));
  }
  const double raise = std::pow(10.0, (kTargetLufs - lufs) / 20.0), ceiling = std::pow(10.0, -1.0 / 20.0) / meter.peak();
  heard.gain = float(std::min({raise, ceiling, 8.0}));
  heard.sides = whole > 0 ? wide / whole : 0;
  if (levels.size() > 20) {
    std::vector<double> sorted = levels;
    std::sort(sorted.begin(), sorted.end());
    const double usual = sorted[sorted.size() * 7 / 10];
    int low = 0;
    for (double v : levels) low += v < usual * 0.18;
    heard.pauses = double(low) / double(levels.size());
  }
  return heard;
}

constexpr double kNoise = -0.635;

// The first guess, from names and shape alone.
int scoreOf(const Track& t, Hint hint, int alike) {
  const double loop = t.loops && t.sampleRate > 0 ? double(t.loopEnd - t.loopStart) / t.sampleRate : 0;
  int score = 0;
  if (hint == Hint::Music) score += 4;
  if (hint == Hint::Sound) score -= 4;
  if (loop >= 20) score += 3;
  else if (loop >= 8) score += 1;
  if (t.play >= 90) score += 2;
  else if (t.play >= 40) score += 1;
  else if (t.play < 15) score -= 3;
  else score -= 1;
  if (t.channels == 1) score -= 2;
  // Hundreds of files of one kind, none looping: lines of speech.
  // (Not files named as music: Ocarina of Time on the Switch 2 keeps its songs as hundreds of BGM_ layers that don't loop.)
  if (!t.loops && alike > 400 && hint != Hint::Music && (t.play < 75 || t.channels == 1)) score -= 2;
  // Found by its shape, with no name to go by: two sides that differ were worked out from the sound, and talk has one.
  if (t.channels >= 2 && hasSuffix(t.file, "g.genh")) score += alike > 400 ? 5 : 3;
  // (Eurocom's later archives say only numbers: what is long and has two sides is listened to.)
  if (t.channels >= 2 && hint == Hint::None && hasSuffix(t.file, ".sfx") && t.file.find(".000/") != std::string::npos) score += 2;
  return score;
}

libvgmstream_config_t config(bool loopForever) {
  libvgmstream_config_t cfg{};
  cfg.allow_play_forever = loopForever;
  cfg.play_forever = loopForever;
  cfg.loop_count = 2;
  cfg.fade_time = 8;
  cfg.auto_downmix_channels = 2;
  cfg.force_sfmt = LIBVGMSTREAM_SFMT_PCM16;
  return cfg;
}

// A sequence for the console's own sound driver: its length comes from playing the notes through once.
template <typename Play>
void addSequence(Play&& play, const Entry& entry, int subsong, std::string title, int rate, const char* codec, std::vector<Track>& tracks) {
  int64_t length = 0, loopStart = 0, loopEnd = 0;
  play.measure(length, loopStart, loopEnd);
  Track track;
  track.file = entry.path;
  track.subsong = subsong;
  track.title = std::move(title);
  track.sampleRate = rate;
  track.channels = 2;
  track.samples = length;
  track.loops = loopEnd > loopStart && loopStart >= 0;
  track.loopStart = loopStart;
  track.loopEnd = loopEnd;
  track.codec = codec;
  tracks.push_back(std::move(track));
}

void addSequences(Container& container, const Entry& entry, std::vector<Track>& tracks) {
  auto source = container.open(entry);
  if (!source) return;
  std::vector<std::pair<int, int>> seen;
  std::set<std::pair<int, int64_t>> versions;
  const std::vector<SdatSequence> all = sdatSequences(*source);
  // Archives with songs among their sequences, and the word all their names begin with ("SE_SONG1", "SE_SHOP").
  std::map<int, std::string> mixed;
  auto first = [](const std::string& name) { return name.substr(0, name.find('_') + 1); };
  for (const SdatSequence& seq : all) if (!seq.shelf.empty() && hintOf(tidy(seq.name)) == Hint::Music) mixed.emplace(seq.index >> 16, first(seq.name));
  for (const SdatSequence& seq : all) if (const auto it = mixed.find(seq.index >> 16); it != mixed.end() && !seq.shelf.empty() && first(seq.name) != it->second) it->second.clear();
  for (const SdatSequence& seq : all) {
    if (std::find(seen.begin(), seen.end(), std::make_pair(seq.file, seq.bank)) != seen.end()) continue;
    seen.emplace_back(seq.file, seq.bank);
    if (scanStopped()) return;
    addSequence(SseqPlayer(source, seq.index, 0, 0), entry, seq.index + 1, tidy(seq.name), SseqPlayer::kRate, "DS sequence", tracks);
    // (Its own name says whether it is music, or else its archive's does: "airRaidSiren" lies in SEQ_SOUND_FX. Not when songs lie there
    // too: Fantasy Slots keeps its songs and its shop's in one called SE.)
    const auto among = mixed.find(seq.index >> 16);
    if (among != mixed.end() && hintOf(tidy(among->second)) == Hint::Sound) tracks.back().about = tidy(seq.name.substr(among->second.size()));
    if (!seq.shelf.empty() && among == mixed.end() && hintOf(tidy(seq.name)) == Hint::None) tracks.back().about = tidy(seq.shelf);
    // (What is short in a sequence archive is an effect, and there are thousands of them.)
    if (seq.archive && playSeconds(tracks.back()) < (tracks.back().loops ? 12 : 8)) tracks.pop_back();
    // (One song for twenty radios: the same notes through other instruments. Animal Crossing.)
    else if (seq.archive && playSeconds(tracks.back()) >= 40) {
      const int archive = seq.index >> 16;
      const int64_t length = tracks.back().samples / (SseqPlayer::kRate / 4);
      if (versions.count({archive, length}) || versions.count({archive, length - 1}) || versions.count({archive, length + 1})) tracks.pop_back();
      else versions.insert({archive, length});
    }
  }
}

// A DS game's library of Impulse Tracker songs (Griptonite's games), opened once while the game is. Null: another file.
std::shared_ptr<ItLibrary> itLibrary(Container& container, const Entry& entry) {
  if (entry.size < 4096 || std::strcmp(container.format(), "Nintendo DS") != 0) return nullptr;
  const std::string key = "it:" + entry.path;
  {
    std::lock_guard<std::mutex> lock(container.noteLock);
    if (const auto it = container.notes.find(key); it != container.notes.end()) return std::static_pointer_cast<ItLibrary>(it->second);
  }
  auto library = ItLibrary::open(container.open(entry));
  if (!library) return nullptr;
  std::lock_guard<std::mutex> lock(container.noteLock);
  return std::static_pointer_cast<ItLibrary>(container.notes.emplace(key, std::move(library)).first->second);
}
bool addItSongs(Container& container, const Entry& entry, std::vector<Track>& tracks) {
  const auto library = itLibrary(container, entry);
  if (!library) return false;
  for (size_t i = 0; i < library->songs() && !scanStopped(); ++i) {
    const ItPlayer play(library->song(i), 0, 0);
    if (play.ok()) addSequence(play, entry, int(i) + 1, "Song " + std::to_string(i + 1), ItPlayer::kRate, "Impulse Tracker sequence", tracks);
  }
  return true;
}

// A DS game's song that is a file of samples and rows: FastTracker 2's (plain, or packed after "SDPC": Red Bull BC One), or ProTracker's.
struct RowSong {
  std::shared_ptr<XmSong> xm;
  std::shared_ptr<Module> module;
};
RowSong rowSong(Container& container, const Entry& entry) {
  RowSong out;
  const std::string kind = extensionOf(entry.path);
  if (entry.size < 0x150 || entry.size > (16 << 20) || std::strcmp(container.format(), "Nintendo DS") != 0) return out;
  const auto source = container.open(entry);
  uint8_t h[24];
  if (!source || !source->read(0, h, sizeof h)) return out;
  const bool packed = std::memcmp(h, "SDPC", 4) == 0;
  if (!packed && std::memcmp(h, "Extended Module: ", 17) != 0 && kind != "mod") return out;
  std::vector<uint8_t> bytes(static_cast<size_t>(entry.size));
  if (!source->read(0, bytes.data(), bytes.size())) return out;
  if (packed) {
    const size_t size = le32(h + 4);
    if (kind != "xm" || size > (16u << 20)) return out;
    bytes = unpackLzo(bytes.data() + 8, bytes.size() - 8, size);
  }
  if (bytes.size() > 336 && std::memcmp(bytes.data(), "Extended Module: ", 17) == 0) out.xm = xmSong(bytes.data(), bytes.size());
  else if (kind == "mod" && modSize(bytes.data(), bytes.size())) out.module = modModule(bytes.data(), bytes.size());
  if (out.module) ModulePlayer::measure(out.module);
  return out;
}
bool addRowSong(Container& container, const Entry& entry, std::vector<Track>& tracks) {
  const RowSong song = rowSong(container, entry);
  std::string title = tidy(baseName(entry.path));
  if (title.find_first_not_of("0123456789") == std::string::npos) title = "Song " + title;
  if (song.xm) {
    const auto play = xmPlayer(song.xm, 0, 0, true);
    if (!play || !play->ok()) return false;
    addSequence(*play, entry, 1, std::move(title), kXmRate, "FastTracker 2 sequence", tracks);
    return true;
  }
  if (!song.module || song.module->seconds <= 0) return false;
  Track track;
  track.file = entry.path, track.subsong = 1, track.title = std::move(title), track.codec = "ProTracker sequence";
  track.sampleRate = ModulePlayer::kRate, track.channels = 2;
  track.samples = track.loopEnd = std::llround(song.module->seconds * ModulePlayer::kRate);
  track.loops = song.module->loop >= 0, track.loopStart = track.loops ? std::llround(song.module->loop * ModulePlayer::kRate) : 0;
  if (!track.loops) track.loopEnd = 0;
  tracks.push_back(std::move(track));
  return true;
}
// The DS library's sets of such songs (xm.h).
std::shared_ptr<XmSet> rowSet(Container& container, const Entry& entry) {
  if (entry.size < 0x150 || entry.size > (16 << 20) || std::strcmp(container.format(), "Nintendo DS") != 0) return nullptr;
  const auto source = container.open(entry);
  uint8_t h[16];
  if (!source || !source->read(0, h, sizeof h) || !xmSetHead(h, source->size())) return nullptr;
  std::vector<uint8_t> bytes(static_cast<size_t>(source->size()));
  return source->read(0, bytes.data(), bytes.size()) ? xmSet(std::move(bytes)) : nullptr;
}
bool addRowSet(Container& container, const Entry& entry, std::vector<Track>& tracks) {
  const auto set = rowSet(container, entry);
  if (!set) return false;
  for (size_t i = 0; i < xmSetCount(*set) && !scanStopped(); ++i) {
    const auto play = xmPlayer(xmSetSong(*set, i), 0, 0, true);
    if (play && play->ok()) addSequence(*play, entry, int(i) + 1, xmSetCount(*set) == 1 ? tidy(baseName(entry.path)) : "Song " + std::to_string(tracks.size() + 1), kXmRate, "FastTracker 2 sequence", tracks);
  }
  return true;
}
// "LS_SOUND" songs (xm.h): the table of instruments has the song's name, the samples lie in the sound archive of the same folder.
std::shared_ptr<XmSong> lsRows(Container& container, const Entry& entry) {
  if (extensionOf(entry.path) != "ls" || std::strcmp(container.format(), "Nintendo DS") != 0) return nullptr;
  auto whole = [&](const Entry& e) {
    const auto source = e.size > 0 && e.size <= (32 << 20) ? container.open(e) : nullptr;
    std::vector<uint8_t> bytes(source ? static_cast<size_t>(source->size()) : 0);
    if (source && !source->read(0, bytes.data(), bytes.size())) bytes.clear();
    return bytes;
  };
  const std::vector<uint8_t> song = whole(entry);
  if (song.size() < 16 || !lsSongHead(song.data(), int64_t(song.size()))) return nullptr;
  const Entry* const info = container.find(entry.path.substr(0, entry.path.size() - 3) + "info.dat");
  const Entry* const archive = container.find(entry.path.substr(0, entry.path.find_last_of('/') + 1) + "sound_data.sdat");
  return info && archive ? lsSong(song, whole(*info), whole(*archive)) : nullptr;
}
bool addLsRows(Container& container, const Entry& entry, std::vector<Track>& tracks) {
  const auto song = lsRows(container, entry);
  const auto play = song ? xmPlayer(song, 0, 0, true) : nullptr;
  if (!play || !play->ok()) return false;
  addSequence(*play, entry, 1, tidy(baseName(entry.path)), kXmRate, "FastTracker 2 sequence", tracks);
  return true;
}
class RowPack : public PackPlayer {
public:
  explicit RowPack(std::unique_ptr<TrackerPlayer> p) : p_(std::move(p)) {}
  int rate() const override { return kXmRate; }
  int render(int16_t* stereo, int frames) override { return p_->render(stereo, frames); }
  void seek(int64_t sample) override { p_->seek(sample); }
  int64_t position() const override { return p_->position(); }

private:
  std::unique_ptr<TrackerPlayer> p_;
};

// The songs and banks of Procyon's driver in a DS game, looked up once while it is open: a song only says its banks' numbers. Null: this file holds none.
struct DseGame {
  std::map<std::string, std::vector<DsePlace>> songs;
  DseBanks banks;
};
std::shared_ptr<DseGame> dseGame(Container& container, const Entry& entry) {
  if (entry.size < 0x100 || std::strcmp(container.format(), "Nintendo DS") != 0) return nullptr;
  const std::string key = "dse:";
  std::shared_ptr<DseGame> game;
  {
    std::lock_guard<std::mutex> lock(container.noteLock);
    if (const auto it = container.notes.find(key); it != container.notes.end()) game = std::static_pointer_cast<DseGame>(it->second);
  }
  if (!game) {
    // (Asked for every file of every DS game: the rest is only looked at when this one is such a file.)
    if (dsePlaces(container.open(entry), entry.size).empty()) return nullptr;
    game = std::make_shared<DseGame>();
    for (const Entry& e : container.files()) {
      if (e.size < 0x60) continue;
      for (DsePlace& place : dsePlaces(container.open(e), e.size)) {
        if (place.song) game->songs[e.path].push_back(std::move(place));
        else game->banks.add(e.path, std::move(place.file), place.offset, place.size);
      }
    }
    std::lock_guard<std::mutex> lock(container.noteLock);
    game = std::static_pointer_cast<DseGame>(container.notes.emplace(key, std::move(game)).first->second);
  }
  return game->songs.count(entry.path) ? game : nullptr;
}
std::unique_ptr<DsePlayer> dsePlayer(const DseGame& game, const std::string& path, size_t number, int loops, double fade, bool sounds) {
  const auto it = game.songs.find(path);
  if (it == game.songs.end() || number >= it->second.size()) return nullptr;
  const DsePlace& place = it->second[number];
  std::vector<uint8_t> song(static_cast<size_t>(place.size));
  if (!place.file->read(place.offset, song.data(), song.size())) return nullptr;
  auto play = std::make_unique<DsePlayer>(song, path, game.banks, loops, fade, sounds);
  return play->ok() ? std::move(play) : nullptr;
}
bool addDseSongs(Container& container, const Entry& entry, std::vector<Track>& tracks) {
  const auto game = dseGame(container, entry);
  if (!game) return false;
  const auto& places = game->songs[entry.path];
  for (size_t i = 0; i < places.size() && !scanStopped(); ++i) {
    const auto play = dsePlayer(*game, entry.path, i, 0, 0, false);
    if (!play) continue;
    uint8_t h[0x40];
    places[i].file->read(places[i].offset, h, sizeof h);
    const std::string label = dseLabel(h, sizeof h);
    addSequence(*play, entry, int(i) + 1, label.empty() ? "Song " + std::to_string(tracks.size() + 1) : tidy(label), DsePlayer::kRate, "Procyon sequence", tracks);
  }
  return true;
}

// The sound archives of the Wii, the 3DS, the Wii U and the Switch, opened once while the game is.
std::shared_ptr<NwArchive> nwArchive(Container& container, const Entry& entry) {
  const std::string key = "nw:" + entry.path;
  {
    std::lock_guard<std::mutex> lock(container.noteLock);
    if (const auto it = container.notes.find(key); it != container.notes.end()) return std::static_pointer_cast<NwArchive>(it->second);
  }
  const std::string folder = entry.path.substr(0, entry.path.rfind('/') + 1);
  auto archive = openNwArchive(container.open(entry), [&container, folder](const std::string& path) -> std::shared_ptr<Source> {
    const Entry* other = container.find(folder + path);
    return other ? container.open(*other) : nullptr;
  });
  std::lock_guard<std::mutex> lock(container.noteLock);
  return std::static_pointer_cast<NwArchive>(container.notes.emplace(key, std::move(archive)).first->second);
}
bool nwArchiveFile(const std::string& kind) { return kind == "bcsar" || kind == "bfsar" || kind == "brsar"; }

// A tune the player writes, kept as one little sequence for every note and voice (Animal Crossing: City Folk has 2,292 of
// them): "CAT00_G3", "CAT00_A3" and so on. Gives the beginnings of such names; what has a whole scale is no song.
std::set<std::string> scales(const std::vector<NwSequence>& all) {
  std::map<std::string, std::set<std::string>> notes;
  for (const NwSequence& q : all) {
    const size_t at = q.name.rfind('_');
    if (at == std::string::npos || q.name.size() != at + 3) continue;
    if (q.name[at + 1] >= 'A' && q.name[at + 1] <= 'G' && q.name[at + 2] >= '2' && q.name[at + 2] <= '6')
      notes[q.name.substr(0, at)].insert(q.name.substr(at + 1));
  }
  std::set<std::string> found;
  for (const auto& [stem, has] : notes)
    if (has.size() >= 5) found.insert(stem);
  return found;
}
bool ofScale(const std::string& name, const std::set<std::string>& stems) {
  const size_t at = name.rfind('_');
  if (stems.empty() || at == std::string::npos || !stems.count(name.substr(0, at))) return false;
  const std::string last = name.substr(at + 1);
  return last.size() == 2 || last.compare(0, 3, "rnd") == 0;
}

void addNwSequences(Container& container, const Entry& entry, std::vector<Track>& tracks) {
  const auto archive = nwArchive(container, entry);
  if (!archive) return;
  std::set<std::tuple<uint32_t, uint32_t, int>> seen;
  const std::string kind = extensionOf(entry.path);
  const char* codec = kind == "bcsar" ? "3DS sequence" : kind == "brsar" ? "Wii sequence" : "Wii U sequence";
  const auto& all = nwSequences(*archive);
  const std::set<std::string> single = scales(all);
  for (const NwSequence& q : all) {
    if (scanStopped()) return;
    if (ofScale(q.name, single)) continue;
    if (!seen.insert({q.file, q.start, q.bank}).second) continue;
    // (What lies with many others in one file is an effect, and there are thousands of them.)
    if (q.shared && hintOf(q.name) == Hint::Sound) continue;
    addSequence(NwSeqPlayer(archive, q.index, 0, 0), entry, q.index + 1, tidy(q.name), NwSeqPlayer::kRate, codec, tracks);
    if (q.shared && playSeconds(tracks.back()) < (tracks.back().loops ? 12 : 8)) tracks.pop_back();
  }
}

// GameCube songs kept as notes (Nintendo's first JAudio): the set-up file names the banks, the waves and the songs.
std::shared_ptr<JaiArchive> jaiArchive(Container& container, const Entry& entry) {
  const std::string key = "jai:" + entry.path;
  {
    std::lock_guard<std::mutex> lock(container.noteLock);
    if (const auto it = container.notes.find(key); it != container.notes.end()) return std::static_pointer_cast<JaiArchive>(it->second);
  }
  const std::string folder = entry.path.substr(0, entry.path.rfind('/') + 1);
  const bool program = extensionOf(entry.path) == "dol";
  // (A set-up kept in the program or in an archive names its files from the disc's sound folder.)
  std::string sounds;
  for (const Entry& e : container.listed()) {
    const size_t at = lowerCase(e.path).find("audiores/");
    if (at != std::string::npos && e.path.find('/') == at + 8) { sounds = e.path.substr(0, at + 9); break; }
  }
  const JaiBeside beside = [&container, folder, sounds](const std::string& path) -> std::shared_ptr<Source> {
    const Entry* other = container.find(folder + path);
    if (!other && !sounds.empty()) other = container.find(sounds + path);
    return other ? container.open(*other) : nullptr;
  };
  auto archive = program ? findJaiArchive(container.open(entry), beside) : openJaiArchive(container.open(entry), beside);
  if (archive && !jaiHasSongs(*archive)) {
    // (The later layout: the songs are files of their own in the sound folder, often inside an archive there.)
    std::vector<std::string> songs;
    for (const Entry& e : container.under(folder)) if (extensionOf(e.path) == "bms") songs.push_back(e.path.substr(folder.size()));
    if (!sounds.empty() && sounds != folder) {
      for (const Entry& e : container.under(sounds)) if (extensionOf(e.path) == "bms" && e.path.compare(0, folder.size(), folder) != 0) songs.push_back(e.path.substr(sounds.size()));
    }
    std::sort(songs.begin(), songs.end());
    for (const std::string& s : songs) addJaiSongFile(*archive, s);
    if (songs.empty()) archive = nullptr;
  }
  std::lock_guard<std::mutex> lock(container.noteLock);
  return std::static_pointer_cast<JaiArchive>(container.notes.emplace(key, std::move(archive)).first->second);
}

bool jaiSetup(const Entry& entry) {
  const std::string kind = extensionOf(entry.path);
  return kind == "aaf" || kind == "baa" || entry.path == "&&systemdata/main.dol";
}

void addJaiSequences(Container& container, const Entry& entry, std::vector<Track>& tracks) {
  const auto archive = jaiArchive(container, entry);
  if (!archive) return;
  // (Super Mario Galaxy's "..._midi" run unheard beside recorded songs, to tell the game the beat and the chords.)
  const bool recorded = std::any_of(container.listed().begin(), container.listed().end(), [](const Entry& e) { return extensionOf(e.path) == "ast"; });
  for (const JaiSequence& q : jaiSequences(*archive)) {
    if (scanStopped()) return;
    if (q.sounds || hintOf(q.name) == Hint::Sound) continue;
    if (const std::string name = lowerCase(q.name); recorded && (hasSuffix(name, "_midi") || hasSuffix(name, "_midi_cnv") || name.find("_midi.") != std::string::npos || name.find("_midi_cnv.") != std::string::npos)) continue;
    addSequence(JaiSeqPlayer(archive, q.index, 0, 0), entry, q.index + 1, tidy(q.name), JaiSeqPlayer::kRate, "Nintendo sequence", tracks);
    if (playSeconds(tracks.back()) < (tracks.back().loops ? 6 : 8)) tracks.pop_back();
  }
}

// Songs kept as notes in Factor 5's MusyX (GameCube). Its recordings always lie in a file of their own (.samp); the banks
// and the songs are files too, or lie inside a pack: Nintendo's and Genius Sonority's archives, one great file of songs, a
// game's program part. Songs in files of their own go under the disc's first sample file, those in a pack under the pack.
const Entry* musyxSamples(Container& container) {
  for (const Entry& e : container.listed()) if (const std::string k = extensionOf(e.path); k == "samp" || k == "sam") return &e;
  for (const Entry& e : container.files()) if (const std::string k = extensionOf(e.path); k == "samp" || k == "sam") return &e;
  return nullptr;
}
std::vector<uint8_t> wholeEntry(Container& container, const Entry& e, int64_t most) {
  std::vector<uint8_t> d;
  if (e.size <= 0 || e.size > most) return d;
  d.resize(size_t(e.size));
  const auto s = container.open(e);
  if (!s || !s->read(0, d.data(), d.size())) d.clear();
  return d;
}
bool musyxPackKind(const std::string& kind) {
  static const bool any = std::getenv("MUSYXALL") != nullptr;
  if (any) return kind != "samp" && kind != "sam" && kind != "pool" && kind != "proj" && kind != "sdir" && kind != "song" && kind != "son" && kind != "sng";
  return kind == "arc" || kind == "bin" || kind == "wad" || kind == "rel" || kind == "dat" || kind == "fsys" || kind == "slib" || kind == "info";
}
// Sets that belong to one scene each, with a sample file of the same name beside them (Skies of Arcadia Legends): hundreds,
// and many hold the same songs.
bool musyxScene(Container& container, const Entry& e) {
  if (extensionOf(e.path) != "info") return false;
  const std::string stem = e.path.substr(0, e.path.size() - 4);
  return container.find(stem + "samp") != nullptr;
}
// (Such files are many: all but program parts show what they are at their beginning.)
std::vector<uint8_t> musyxPack(Container& container, const Entry& e) {
  const std::string kind = extensionOf(e.path);
  if (e.size < 512 || e.size > (8 << 20) || (kind == "info" && !musyxScene(container, e))) return {};
  if (kind != "rel" && kind != "mmf") {
    std::vector<uint8_t> head(size_t(std::min<int64_t>(e.size, 8192)));
    const auto s = container.open(e);
    if (!s || !s->read(0, head.data(), head.size())) return {};
    bool looks = std::memcmp(head.data(), "FSYS", 4) == 0;
    for (size_t o = 0; !looks && o + 48 <= head.size(); o += 4) {
      if (head[o] || head[o + 1]) continue;
      looks = musyxProject(&head[o], size_t(e.size) - o) || (o + 0x118 <= head.size() && !head[o + 2] && (head[o + 3] == 0x18 || head[o + 3] == 0x58) && musyxNotes(&head[o], size_t(e.size) - o));
    }
    if (!looks) return {};
  }
  return wholeEntry(container, e, 8 << 20);
}
std::string stemOf(const std::string& path) {
  const size_t from = path.rfind('/') + 1, dot = path.rfind('.');
  return path.substr(from, dot == std::string::npos || dot < from ? std::string::npos : dot - from);
}
// The sample file a bank belongs to: the one as long as its directory says, of the same name if there are several.
void musyxRecordings(Container& container, std::vector<MusyxBank>& banks) {
  for (MusyxBank& b : banks) {
    if (b.samples) continue;
    const int64_t want = musyxExtent(b.directory);
    const Entry* best = nullptr;
    for (const Entry& e : container.files()) {
      if (const std::string k = extensionOf(e.path); k != "samp" && k != "sam") continue;
      if (e.size < want || e.size > want + 4096) continue;
      const std::string own = b.name.substr(b.name.rfind('/') + 1);
      if (!best || (stemOf(e.path) == own && stemOf(best->path) != own) || (stemOf(best->path) != own && e.size < best->size)) best = &e;
    }
    if (best) b.samples = container.open(*best);
  }
  banks.erase(std::remove_if(banks.begin(), banks.end(), [](const MusyxBank& b) { return !b.samples; }), banks.end());
}
// (Banks that bring their recordings and their song: Resident Evil's "bgm/sg00.snd", Resident Evil 3's "SOUND/bgm/main00.dat".)
bool musyxAlone(const std::string& path, const std::string& kind) { return kind == "snd" || kind == "msm" || (kind == "dat" && lowerCase(path).find("sound/bgm/") != std::string::npos); }
// Camelot's discs (Mario Golf, Mario Power Tennis): folders and files have only letters for names. Most files are squeezed: 1 or 2, how long they are, then
// eight marks a byte, each a byte as it is or a piece from up to 4,095 before (as in their Golden Sun). Empty when it isn't one.
std::vector<uint8_t> unpackedCamelot(const std::vector<uint8_t>& b) {
  const size_t size = b.size() > 8 && (b[0] == 1 || b[0] == 2) ? size_t(b[1]) << 16 | size_t(b[2]) << 8 | b[3] : 0;
  std::vector<uint8_t> out;
  out.reserve(size);
  for (size_t p = 4; out.size() < size;) {
    if (p >= b.size()) return {};
    const int marks = b[p++];
    for (int bit = 128; bit && out.size() < size; bit >>= 1) {
      if (p + 1 >= b.size() && ((marks & bit) || p >= b.size())) return {};
      if (!(marks & bit)) {
        out.push_back(b[p++]);
        continue;
      }
      const size_t back = size_t(b[p] & 0xF0) << 4 | b[p + 1];
      size_t count = b[p] & 15;
      p += 2;
      if (!back || back > out.size()) return {};
      if (!count) {
        if (p >= b.size()) return {};
        count = size_t(b[p++]) + 16;
      }
      for (++count; count && out.size() < size; --count) out.push_back(out[out.size() - back]);
    }
  }
  return out;
}
// Their music: the four parts of a bank one after the other (instruments, project, directory, recordings), the songs somewhere. The first bank with songs in its
// project stands for all of them.
struct MusyxNameless {
  std::vector<size_t> banks;  // where the instruments' files stand in the list
  std::string path;
};
std::shared_ptr<MusyxNameless> musyxNameless(Container& container) {
  {
    std::lock_guard<std::mutex> lock(container.noteLock);
    if (const auto it = container.notes.find("musyx nameless"); it != container.notes.end()) return std::static_pointer_cast<MusyxNameless>(it->second);
  }
  auto found = std::make_shared<MusyxNameless>();
  const auto& files = container.files();
  const size_t bare = size_t(std::count_if(files.begin(), files.end(), [](const Entry& e) { return e.path.size() == 5 && e.path[1] == '/' && e.path[3] == '/'; }));
  if (bare > 100 && bare * 10 > files.size() * 9 && container.find("&&systemdata/main.dol")) {
    for (size_t i = 0; i + 3 < files.size() && !scanStopped(); ++i) {
      uint8_t h[16];
      if (files[i + 1].size < 40 || files[i + 1].size > 1 << 20 || files[i].size < 32 || files[i].size > 4 << 20 || files[i + 2].size < 32 || files[i + 2].size > 1 << 20) continue;
      const auto head = container.open(files[i + 1]);
      if (!head || !head->read(0, h, 16) || (h[0] && h[0] != 1)) continue;
      auto project = wholeEntry(container, files[i + 1], 1 << 20);
      if (h[0]) project = unpackedCamelot(project);
      if (!musyxProject(project.data(), project.size()) || project[7]) continue;  // (no songs)
      auto directory = wholeEntry(container, files[i + 2], 1 << 20);
      for (int packed = 0; packed < 2; ++packed) {
        if (packed) directory = unpackedCamelot(directory);
        const int64_t want = directory.empty() ? 0 : musyxExtent(directory);
        if (want <= 0 || files[i + 3].size < want || files[i + 3].size > want + 4096) continue;
        found->banks.push_back(i);
        if (found->path.empty()) found->path = files[i].path;
        break;
      }
    }
  }
  std::lock_guard<std::mutex> lock(container.noteLock);
  return std::static_pointer_cast<MusyxNameless>(container.notes.emplace("musyx nameless", found).first->second);
}
// (Factor 5: "data.dat" with its list beside it, "data.dir", a line for each piece: its name, where it begins, how long it is.)
bool musyxLevelled(Container& container, const Entry& entry) {
  return entry.path.size() > 9 && entry.path.compare(entry.path.size() - 9, 9, "/data.dat") == 0 && container.find(entry.path.substr(0, entry.path.size() - 3) + "dir") && container.find("&&systemdata/main.dol");
}
std::shared_ptr<MusyxArchive> musyxLevelArchive(Container& container, const Entry& entry) {
  const auto text = wholeEntry(container, *container.find(entry.path.substr(0, entry.path.size() - 3) + "dir"), 1 << 20);
  const std::string list(text.begin(), text.end()), piece = "\naudio/data ";
  const size_t line = list.rfind("resname", 0) == 0 ? list.find(piece) : std::string::npos;
  long long from = 0, size = 0;
  if (line == std::string::npos || std::sscanf(list.c_str() + line + piece.size(), "%lld %lld", &from, &size) != 2 || from <= 0 || size <= 0 || from + size > entry.size) return nullptr;
  const std::string folder = entry.path.substr(0, entry.path.size() - 8);
  MusyxParts parts = musyxLevels(slice(container.open(entry), from, size), [&](int number) -> std::shared_ptr<Source> {
    char name[24];
    std::snprintf(name, sizeof name, "dg%05d.vsp", number);
    const Entry* e = container.find(folder + name);
    return e ? container.open(*e) : nullptr;
  }, [](std::shared_ptr<Source> file) {
    std::vector<int16_t> pcm;
    libstreamfile_t* f = openSource(nullptr, std::move(file), "stream.logg");
    libvgmstream_config_t cfg = config(false);
    libvgmstream_t* lib = f ? libvgmstream_create(f, 0, &cfg) : nullptr;
    if (f) libstreamfile_close(f);
    if (lib && lib->format->channels == 2 && lib->format->stream_samples < 48 << 20) {
      pcm.resize(size_t(lib->format->stream_samples) * 2);
      size_t done = 0;
      while (done < pcm.size()) {
        if (libvgmstream_fill(lib, pcm.data() + done, int(std::min<size_t>(8192, (pcm.size() - done) / 2))) < 0 || lib->decoder->buf_samples <= 0) break;
        done += size_t(lib->decoder->buf_samples) * 2;
      }
    }
    if (lib) libvgmstream_free(lib);
    return pcm;
  });
  return parts.songs.empty() ? nullptr : openMusyx(std::move(parts.banks), std::move(parts.songs));
}
std::shared_ptr<MusyxArchive> musyxArchive(Container& container, const Entry& entry) {
  const std::string key = "musyx:" + entry.path;
  {
    std::lock_guard<std::mutex> lock(container.noteLock);
    if (const auto it = container.notes.find(key); it != container.notes.end()) return std::static_pointer_cast<MusyxArchive>(it->second);
  }
  const Entry* first = musyxSamples(container);
  const std::string own = extensionOf(entry.path);
  std::shared_ptr<MusyxArchive> archive;
  if (own == "dat" && musyxLevelled(container, entry)) {
    archive = musyxLevelArchive(container, entry);
    std::lock_guard<std::mutex> lock(container.noteLock);
    return std::static_pointer_cast<MusyxArchive>(container.notes.emplace(key, std::move(archive)).first->second);
  }
  if (own.empty()) {
    const auto bare = musyxNameless(container);
    if (bare->path != entry.path) return nullptr;
    const auto& files = container.files();
    MusyxParts parts;
    for (const size_t i : bare->banks) {
      MusyxBank b;
      const auto part = [&](size_t n, auto good) {
        auto raw = wholeEntry(container, files[i + n], 4 << 20);
        return good(raw) ? raw : unpackedCamelot(raw);
      };
      b.name = "Bank " + std::to_string(parts.banks.size() + 1);
      b.pool = part(0, [](const std::vector<uint8_t>& d) { return d.size() > 4 && !d[0]; });
      b.project = part(1, [](const std::vector<uint8_t>& d) { return musyxProject(d.data(), d.size()); });
      b.directory = part(2, [&](const std::vector<uint8_t>& d) { const int64_t want = musyxExtent(d); return want > 0 && files[i + 3].size >= want && files[i + 3].size <= want + 4096; });
      b.samples = container.open(files[i + 3]);
      parts.banks.push_back(std::move(b));
    }
    for (const Entry& e : files) {
      uint8_t h[4];
      if (e.size < 0x118 || e.size > 1 << 20 || !extensionOf(e.path).empty()) continue;
      const auto head = container.open(e);
      if (!head || !head->read(0, h, 4) || h[0] || h[1] || h[2] || h[3] != 0x18) continue;
      MusyxNotes n;
      n.data = wholeEntry(container, e, 1 << 20);
      if (!musyxNotes(n.data.data(), n.data.size())) continue;
      n.name = "Song " + std::to_string(parts.songs.size() + 1), n.nameless = true;
      parts.songs.push_back(std::move(n));
    }
    archive = openMusyx(std::move(parts.banks), std::move(parts.songs));
    std::lock_guard<std::mutex> lock(container.noteLock);
    return std::static_pointer_cast<MusyxArchive>(container.notes.emplace(key, std::move(archive)).first->second);
  }
  if (!first && musyxAlone(entry.path, own)) {
    MusyxParts parts = musyxOwn(container.open(entry), stemOf(entry.path));
    if (parts.banks.empty()) return nullptr;
    if (!parts.songs.empty()) return openMusyx(std::move(parts.banks), std::move(parts.songs));
    // (Only the instruments: all such banks of the disc with all its songs, under the first of them.)
    for (const Entry& e : container.files()) {
      const std::string kind = extensionOf(e.path);
      if (kind == "snd" && e.path != entry.path) {
        MusyxParts more = musyxOwn(container.open(e), stemOf(e.path));
        if (more.banks.empty() || !more.songs.empty()) continue;
        if (&e < &entry) return nullptr;
        parts.banks.push_back(std::move(more.banks[0]));
      } else if (kind == "song") {
        MusyxNotes n;
        n.data = wholeEntry(container, e, 4 << 20);
        if (!musyxNotes(n.data.data(), n.data.size())) continue;
        n.name = stemOf(e.path), n.folder = e.path.substr(0, e.path.rfind('/') + 1);
        parts.songs.push_back(std::move(n));
      }
    }
    if (parts.songs.empty()) return nullptr;
    archive = openMusyx(std::move(parts.banks), std::move(parts.songs));
  }
  if (first && (first->path == entry.path || musyxPackKind(own))) {
    MusyxParts parts;
    if (first->path == entry.path) {
      for (const Entry& e : container.files()) {
        const std::string kind = extensionOf(e.path);
        if (kind != "song" && kind != "sng" && kind != "son") continue;
        MusyxNotes n;
        n.data = wholeEntry(container, e, 4 << 20);
        if (!musyxNotes(n.data.data(), n.data.size())) continue;
        n.name = stemOf(e.path), n.folder = e.path.substr(0, e.path.rfind('/') + 1);
        parts.songs.push_back(std::move(n));
      }
    } else {
      const std::vector<uint8_t> pack = musyxPack(container, entry);
      if (!pack.empty()) parts = musyxParts(pack, stemOf(entry.path));
      musyxRecordings(container, parts.banks);
    }
    if (!parts.songs.empty() && parts.banks.empty()) {
      for (const Entry& e : container.files()) {
        const std::string kind = extensionOf(e.path);
        if (kind == "proj" || kind == "pro") {
          MusyxBank b;
          b.project = wholeEntry(container, e, 4 << 20);
          if (!musyxProject(b.project.data(), b.project.size())) continue;
          const std::string stem = e.path.substr(0, e.path.size() - kind.size());
          const bool brief = kind == "pro";
          const Entry* pool = container.find(stem + (brief ? "poo" : "pool"));
          const Entry* directory = container.find(stem + (brief ? "sdi" : "sdir"));
          const Entry* samples = container.find(stem + (brief ? "sam" : "samp"));
          if (!pool || !directory) continue;
          b.name = stem.substr(0, stem.size() - 1), b.pool = wholeEntry(container, *pool, 16 << 20), b.directory = wholeEntry(container, *directory, 16 << 20);
          if (samples) b.samples = container.open(*samples);
          parts.banks.push_back(std::move(b));
        } else if (kind == "mmf" || kind == "fsys" || kind == "arc") {
          if (kind == "fsys" && lowerCase(stemOf(e.path)).find("common") == std::string::npos) continue;
          // (One beside a sample file of its name: Resident Evil Zero.)
          const std::string stem = e.path.substr(0, e.path.size() - kind.size());
          if (kind == "arc" && !container.find(stem + "sam") && !container.find(stem + "samp")) continue;
          for (MusyxBank& b : musyxParts(musyxPack(container, e), stemOf(e.path)).banks) parts.banks.push_back(std::move(b));
        }
      }
      musyxRecordings(container, parts.banks);
    }
    if (!parts.banks.empty() && !parts.songs.empty()) archive = openMusyx(std::move(parts.banks), std::move(parts.songs));
  }
  if (own == "info") return archive;  // (Too many to keep.)
  std::lock_guard<std::mutex> lock(container.noteLock);
  return std::static_pointer_cast<MusyxArchive>(container.notes.emplace(key, std::move(archive)).first->second);
}
// Of the scenes' songs, which scene is the first with each.
using MusyxScenes = std::map<uint64_t, std::string>;
std::shared_ptr<MusyxScenes> musyxScenes(Container& container) {
  static std::mutex one;
  std::lock_guard<std::mutex> alone(one);
  {
    std::lock_guard<std::mutex> lock(container.noteLock);
    if (const auto it = container.notes.find("musyx scenes"); it != container.notes.end()) return std::static_pointer_cast<MusyxScenes>(it->second);
  }
  auto first = std::make_shared<MusyxScenes>();
  for (const Entry& e : container.files()) {
    if (!musyxScene(container, e)) continue;
    if (scanStopped()) return first;
    for (const MusyxNotes& n : musyxParts(musyxPack(container, e), "").songs) first->emplace(musyxPrint(n.data), e.path);
  }
  std::lock_guard<std::mutex> lock(container.noteLock);
  container.notes.emplace("musyx scenes", first);
  return first;
}
bool addMusyxSongs(Container& container, const Entry& entry, std::vector<Track>& tracks) {
  const std::string kind = extensionOf(entry.path);
  if (kind != "samp" && kind != "sam" && !musyxPackKind(kind) && !musyxAlone(entry.path, kind) && !(kind.empty() && musyxNameless(container)->path == entry.path) && !musyxLevelled(container, entry)) return false;
  const auto archive = musyxArchive(container, entry);
  if (!archive) return false;
  const auto scenes = kind == "info" ? musyxScenes(container) : nullptr;
  std::set<uint64_t> here;
  for (const MusyxSong& q : musyxSongs(*archive)) {
    if (scanStopped()) return true;
    if (scenes) {
      const auto it = scenes->find(q.print);
      if ((it != scenes->end() && it->second != entry.path) || !here.insert(q.print).second) continue;
    }
    addSequence(MusyxPlayer(archive, q.index, 0, 0, playerVersion(container)), entry, q.index + 1, tidy(q.name), MusyxPlayer::kRate, "MusyX sequence", tracks);
  }
  return true;
}
class MusyxPack : public PackPlayer {
public:
  explicit MusyxPack(std::unique_ptr<MusyxPlayer> p) : p_(std::move(p)) {}
  int rate() const override { return MusyxPlayer::kRate; }
  int render(int16_t* stereo, int frames) override { return p_->render(stereo, frames); }
  void seek(int64_t sample) override { p_->seek(sample); }
  int64_t position() const override { return p_->position(); }

private:
  std::unique_ptr<MusyxPlayer> p_;
};

// A JAudio song for the player, through the same doors as the music packs.
class JaiPack : public PackPlayer {
public:
  explicit JaiPack(std::unique_ptr<JaiSeqPlayer> p) : p_(std::move(p)) {}
  int rate() const override { return JaiSeqPlayer::kRate; }
  int render(int16_t* stereo, int frames) override { return p_->render(stereo, frames); }
  void seek(int64_t sample) override { p_->seek(sample); }
  int64_t position() const override { return p_->position(); }

private:
  std::unique_ptr<JaiSeqPlayer> p_;
};

// Songs kept as notes for Nintendo's own library on the GameCube (gamemusic/syn_seq.h): a MIDI file with a wave table and samples of its name (or the disc's only
// ones), or Resident Evil 4's file of them, with the list of its banks beside it.
bool synFile(const std::string& kind) { return kind == "mid" || kind == "dat"; }
std::vector<SynParts> synParts(Container& container, const Entry& entry) {
  const std::string kind = extensionOf(entry.path);
  if (kind == "dat") {
    const Entry* list = entry.size > 0x1000 ? container.find(entry.path.substr(0, entry.path.size() - 3) + "hed") : nullptr;
    const auto file = list ? container.open(entry) : nullptr;
    uint8_t h[32];
    if (!file || !file->read(0, h, sizeof h)) return {};
    for (size_t i = 4; i < sizeof h; ++i) if (h[i] != h[i - 4] || !h[0]) return {};
    return synBanks(file, wholeEntry(container, *list, 1 << 16));
  }
  const Entry *table = nullptr, *samples = nullptr;
  int tables = 0;
  const Entry* only = nullptr;
  const std::string own = lowerCase(stemOf(entry.path));
  for (const Entry& e : container.files()) {
    const std::string k = extensionOf(e.path);
    if (k == "wt") ++tables, only = &e;
    if (k != "wt" && k != "pcm") continue;
    if (lowerCase(stemOf(e.path)) == own) (k == "wt" ? table : samples) = &e;
  }
  if (!table && tables == 1) {
    table = only;
    for (const Entry& e : container.files()) if (extensionOf(e.path) == "pcm" && lowerCase(stemOf(e.path)) == lowerCase(stemOf(only->path))) samples = &e;
  }
  if (!table || !samples) return {};
  SynParts one;
  one.name = stemOf(entry.path), one.table = wholeEntry(container, *table, 4 << 20), one.notes = wholeEntry(container, entry, 4 << 20), one.samples = container.open(*samples);
  return {one};
}
bool addSynSongs(Container& container, const Entry& entry, std::vector<Track>& tracks) {
  const size_t before = tracks.size();
  int number = 0;
  for (const SynParts& p : synParts(container, entry)) {
    ++number;
    if (scanStopped()) return true;
    if (const auto song = openSyn(p)) addSequence(SynPlayer(song, 0, 0), entry, number, extensionOf(entry.path) == "mid" ? tidy(p.name) : p.name, SynPlayer::kRate, "Nintendo SYN sequence", tracks);
  }
  return tracks.size() > before;
}
class SynPack : public PackPlayer {
public:
  explicit SynPack(std::unique_ptr<SynPlayer> p) : p_(std::move(p)) {}
  int rate() const override { return SynPlayer::kRate; }
  int render(int16_t* stereo, int frames) override { return p_->render(stereo, frames); }
  void seek(int64_t sample) override { p_->seek(sample); }
  int64_t position() const override { return p_->position(); }

private:
  std::unique_ptr<SynPlayer> p_;
};

void addSongs(Container& container, const Entry& entry, std::vector<Track>& tracks) {
  auto source = container.open(entry);
  if (!source) return;
  const auto songs = mp2kSongs(*source);
  for (size_t i = 0; i < songs.size(); ++i) {
    addSequence(Mp2kPlayer(source, songs[i], 0, 0), entry, int(i) + 1, "Song " + std::to_string(i + 1), Mp2kPlayer::kRate, "GBA sequence", tracks);
  }
}

// What the database says of this very cartridge.
std::string cartridgeRecipe(Container& container) {
  if (std::getenv("NODB")) return {};
  const Solution* known = solutionFor(container);
  if (known && !known->kin) for (const std::string& way : known->where) if (way.rfind("n64 ", 0) == 0) return way.substr(4);
  return {};
}

void addCartridge(Container& container, const Entry& entry, std::vector<Track>& tracks) {
  auto source = container.open(entry);
  auto rom = source ? n64Rom(*source, cartridgeRecipe(container)) : nullptr;
  if (!rom) return;
  const int version = playerVersion(container);
  for (const N64Song& song : n64Songs(*rom)) {
    if (scanStopped()) return;
    addSequence(N64Player(rom, song, 0, 0, version), entry, song.number, song.title, N64Player(rom, song, 0, 0, version).rate(), "N64 sequence", tracks);
  }
  int number = 0, sounds = 0;
  for (const N64Stream& s : n64Streams(*rom)) {
    RawSound raw;
    raw.offset = s.at, raw.size = s.size, raw.codec = 'v', raw.rate = s.rate, raw.count = s.samples, raw.coefAt = s.book;
    if (s.loopStart >= 0) raw.loopStart = s.loopStart, raw.loopEnd = s.samples;
    const bool music = double(s.samples - std::max<int64_t>(0, s.loopStart)) / s.rate >= 5;
    tracks.push_back(rawTrack(entry.path, raw, (music ? "Song " : "Sound ") + std::to_string(music ? ++number : ++sounds)));
    tracks.back().music = music;
    tracks.back().about = music ? "music" : "sfx";  // (nothing else in the cartridge says so)
  }
}

// An Arduboy game's songs, each by where it begins in the program.
void addArduboy(Container& container, const Entry& entry, std::vector<Track>& tracks) {
  auto program = container.open(entry);
  if (!program) return;
  int tunes = 0, noises = 0;
  for (const ArduSong& s : arduSongs(*program)) {
    Track t;
    t.file = entry.path;
    t.subsong = s.at;
    t.title = s.tune ? "Song " + std::to_string(++tunes) : "Sound " + std::to_string(++noises);
    t.sampleRate = 44100, t.channels = 2;
    t.samples = std::llround(s.seconds * t.sampleRate);
    if (s.loops) t.loops = true, t.loopStart = 0, t.loopEnd = t.samples;
    t.codec = "Arduboy sequence";
    t.about = s.tune ? "music/once" : "sfx/sequence";
    t.music = s.tune && (s.loops ? s.seconds >= 4 : s.seconds >= 7.5);
    tracks.push_back(std::move(t));
  }
}

// A PICO-8 cart's songs, each by the pattern it begins with.
void addPico(Container& container, const Entry& entry, std::vector<Track>& tracks) {
  auto cart = container.open(entry);
  if (!cart) return;
  const std::string author = picoAuthor(*cart);
  int number = 0;
  for (const PicoSong& s : picoSongs(*cart)) {
    Track t;
    t.file = entry.path;
    t.subsong = s.pattern + 1;
    t.title = "Song " + std::to_string(++number);
    t.artist = author;
    t.sampleRate = 22050, t.channels = 2;
    t.samples = std::llround(s.seconds * t.sampleRate);
    if (s.loop >= 0) t.loops = true, t.loopStart = std::llround(s.loop * t.sampleRate), t.loopEnd = t.samples;
    t.codec = "PICO-8 sequence";
    t.music = s.notes >= 4 && (s.loop >= 0 ? s.seconds - s.loop >= 3 || s.loop >= 20 : s.seconds >= 7.5);
    tracks.push_back(std::move(t));
  }
}

// The same melody again, arranged for another sound card? Three quarters and more of the shorter one's notes, each within a
// tenth of a second; both lists are in order.
bool sameMelody(const std::vector<uint32_t>& a, const std::vector<uint32_t>& b) {
  const auto& few = a.size() < b.size() ? a : b;
  const auto& many = a.size() < b.size() ? b : a;
  if (few.size() < 16) return false;
  size_t same = 0, missed = 0;
  for (const uint32_t n : few) {
    bool found = std::binary_search(many.begin(), many.end(), n) || std::binary_search(many.begin(), many.end(), n + 128) || (n >= 128 && std::binary_search(many.begin(), many.end(), n - 128));
    if (found) ++same;
    else if (++missed * 5 > few.size()) return false;
  }
  return same * 5 >= few.size() * 4;
}

// Rage's DOS games have every song once for each sound card, told apart by two letters of the names, and Little Big
// Adventure in two archives: the version for General MIDI, or else the richest there is. -1: not such a song.
int cardOf(const Track& t, std::string& name) {
  const std::string file = lowerCase(baseName(t.file)), ending = extensionOf(t.file);
  if (ending == "hqr" && t.codec == "XMI sequence") return file.rfind("midi_mi", 0) == 0 ? 0 : file.rfind("midi_sb", 0) == 0 ? 5 : -1;
  if (ending != "snd" || t.codec != "MIDI sequence") return -1;
  static const char* const cards[] = {"gm", "sc", "aw", "gr", "gu", "sb", "la"};
  const size_t at = file.rfind("pd", 0) == 0 ? 2 : 0;
  for (int i = 0; i < 7; ++i) if (file.compare(at, 2, cards[i]) == 0) { name = file.substr(at + 2); return i; }
  return -1;
}

// A DOS game's songs, in whatever files they lie: notes for the sound card's chip, tracker modules, recordings.
void addDos(Container& container, std::vector<Track>& tracks, std::set<std::string>& read) {
  size_t recordings = 0;
  std::set<uint64_t> tunes;
  struct Heard { std::vector<uint32_t> melody; double seconds; size_t track; bool roland; };
  std::vector<Heard> heard;
  // (Some keep their songs once for each sound card, in folders named after them: the ones for our card's chip then.)
  std::set<std::string> forChip;
  const auto twice = [](const std::string& path, std::initializer_list<const char*> cards) -> std::string {
    const std::string low = lowerCase(path);
    for (const char* card : cards) if (const size_t at = low.find("/" + std::string(card) + "/"); at != std::string::npos) return low.substr(0, at) + low.substr(at + 1 + std::strlen(card));
    return {};
  };
  const bool amiga = isAmiga(container);
  int nameless = 0;
  for (const Entry& entry : container.files()) if (auto name = twice(entry.path, {"sndblstr", "adlib", "sblaster", "opl", "fm"}); !name.empty()) forChip.insert(std::move(name));
  const auto stop = [] { return gCancel.load() || scanStopped(); };
  const auto take = [&](const Entry& entry, const std::vector<DosSong>& songs) {
    int number = 0;
    for (const DosSong& s : songs) {
      const bool recording = s.kind == "VOC" || s.kind == "WAV";
      ++number;
      if (recording && (s.seconds < 0.3 || ++recordings > 3000)) continue;
      if (s.tune && !tunes.insert(s.tune).second) continue;
      Track t;
      t.file = s.file;
      if (t.file == entry.path) read.insert(entry.path);
      t.subsong = s.number + 1;
      const std::string own = !s.name.empty() ? tidy(baseName(s.name)) + (s.parts > 1 ? " " + std::to_string(s.number + 1) : "") : tidy(baseName(entry.path)) + (songs.size() > 1 ? " " + std::to_string(number) : "");
      t.title = s.title.size() >= 4 ? s.title : own;
      // (On an Amiga disk without a list of files nothing has a name.)
      if (amiga && s.title.size() < 4 && s.name.empty() && baseName(entry.path).compare(0, 4, "disk") == 0) t.title = "Song " + std::to_string(++nameless);
      t.sampleRate = s.rate, t.channels = recording ? s.channels : 2;
      t.samples = std::llround(s.seconds * s.rate);
      if (s.loop >= 0) t.loops = true, t.loopStart = std::llround(s.loop * s.rate), t.loopEnd = t.samples;
      t.codec = s.kind + (recording ? " recording" : " sequence");
      if (!recording) t.about = s.noise ? "sfx/noise" : s.notes >= 24 && s.seconds >= (s.loop >= 0 ? 12 : 20) ? "music" : "";
      // (Many have each song once for every sound card: the version with the most notes stays, one for the
      // MT-32 only when there is no other.)
      std::string rest;
      const bool alone = s.melody.size() < 16 || cardOf(t, rest) >= 0;
      const auto again = alone ? heard.end() : std::find_if(heard.begin(), heard.end(), [&](const Heard& h) { return std::abs(h.seconds - s.seconds) < std::max(1.0, s.seconds * 0.03) && sameMelody(h.melody, s.melody); });
      if (again != heard.end()) {
        if (again->roland != s.roland ? again->roland : s.melody.size() * 10 > again->melody.size() * 11) tracks[again->track] = std::move(t), again->melody = s.melody, again->seconds = s.seconds, again->roland = s.roland;
        continue;
      }
      if (!alone) heard.push_back({s.melody, s.seconds, tracks.size(), s.roland});
      tracks.push_back(std::move(t));
    }
  };
  if (isAmigaCd(container)) {
    amigaCdFiles(container, [&](const std::string& name, const std::vector<uint8_t>& bytes) {
      if (stop()) return false;
      allow(int64_t(bytes.size()));
      const Entry entry{name, 0, int64_t(bytes.size())};
      take(entry, amigaCdSongs(entry, bytes, stop));
      return true;
    });
    return;
  }
  for (const Entry& entry : container.files()) {
    if (stop()) return;
    if (entry.offset < 0 && entry.path == kAmigaMachine) continue;
    if (!forChip.empty() && forChip.count(twice(entry.path, {"gravis", "gus", "roland", "mt32", "gmidi", "speaker", "tandy"}))) continue;
    allow(entry.size);
    take(entry, dosSongs(container, entry, stop));
  }
  int best = 99;
  std::string name;
  for (const Track& t : tracks) if (const int card = cardOf(t, name); card >= 0) best = std::min(best, card);
  if (best == 99) return;
  tracks.erase(std::remove_if(tracks.begin(), tracks.end(), [&](const Track& t) { return cardOf(t, name) > best; }), tracks.end());
  for (Track& t : tracks) if (name.clear(), cardOf(t, name) == best && !name.empty()) t.title = tidy(name.substr(0, name.rfind('.')));
}

void addPack(Container& container, const Entry& entry, std::vector<Track>& tracks) {
  const auto songs = packSongs(container, entry);
  for (size_t i = 0; i < songs.size(); ++i) {
    const PackSong& song = songs[i];
    Track track;
    track.file = entry.path;
    track.subsong = songs.size() > 1 ? int(i) + 1 : 0;
    track.title = song.title.empty() ? baseName(entry.path) : song.title;
    track.artist = song.artist;
    track.album = song.game;
    track.sampleRate = song.rate;
    track.channels = 2;
    track.samples = song.samples;
    track.loops = song.loopEnd > song.loopStart;
    track.loopStart = song.loopStart;
    track.loopEnd = song.loopEnd;
    track.codec = extensionOf(entry.path);
    track.play = double(song.play) / song.rate;
    tracks.push_back(std::move(track));
  }
}

// Films: what they hold is speech and scenes, never the soundtrack.
bool movieFile(const std::string& kind) {
  for (const char* k : {"bik", "bk2", "sfd", "usm", "pss", "pmf", "thp", "smk", "xmv", "mpg", "mpeg", "m2v", "avi", "wmv", "mp4", "ogv", "vx", "mods", "moflex", "pam", "ivb", "asf", "mov", "flv"}) if (kind == k) return true;
  return false;
}

// The other half of a song kept as one file a channel ("…_left.adp" and "…_right.adp", "…L.dsp" and "…R.dsp"), which
// vgmstream joins when it opens either; empty when the name says nothing of a side.
std::string otherSide(const std::string& file) {
  const size_t dot = file.rfind('.'), slash = file.rfind('/');
  if (dot == std::string::npos || (slash != std::string::npos && dot < slash)) return {};
  const std::string stem = file.substr(0, dot), rest = file.substr(dot);
  // ("….dspl" and "….dspr": the side is in the kind of file.)
  if (rest == ".dspl" || rest == ".dspr") return stem + (rest == ".dspl" ? ".dspr" : ".dspl");
  static const char* const sides[][2] = {{"left", "right"}, {"Left", "Right"}, {"L", "R"}, {"l", "r"}};
  for (const auto& side : sides) {
    for (int way = 0; way < 2; ++way) {
      const std::string here = side[way], there = side[1 - way];
      if (stem.size() > here.size() && stem.compare(stem.size() - here.size(), here.size(), here) == 0) return stem.substr(0, stem.size() - here.size()) + there + rest;
    }
  }
  return {};
}

// (Electronic Arts used .asf for plain sound before Windows Media did.)
bool filmTrack(const Track& t) {
  const std::string kind = extensionOf(t.file);
  return movieFile(kind) && !(kind == "asf" && (t.codec.rfind("Electronic Arts", 0) == 0 || t.codec.rfind("EALayer", 0) == 0 || t.codec.rfind("PlayStation", 0) == 0));
}

// What songs found inside the data file `path` are called: its name, unless that only says "data".
std::string plainName(const std::string& path) {
  static const std::set<std::string> nothing = {
      "data", "maps", "map", "zzdata", "bigfile", "bigfiles", "file", "files", "pack", "packs", "archive", "archives", "stream", "streams", "strm", "str", "sound", "sounds", "snd", "audio", "game", "gamedata", "disc", "disk", "dvd",
      "dvddata", "cd", "cddata", "image", "all", "main", "res", "resource", "resources", "wad", "arc", "afs", "bin", "dat", "pak", "big", "common", "global", "datafile", "alldata", "music", "musics", "bgm", "mus", "ps", "na", "us", "usa"};
  const std::string title = tidy(baseName(path));
  if (path == kWholeDisc) return "Song";
  const auto all = words(baseName(path));
  if (std::all_of(all.begin(), all.end(), [&](const std::string& w) { return nothing.count(w) || w.size() == 1; })) return "Song";
  return title;
}

// Unity games translated with I2 Localization keep each song's name under "MusicName/" and its sound's label (Kingdom
// Hearts Melody of Memory: MusicName/MUSIC0000140, "A Whole New World" in ten languages, Japanese first). The first one
// in Latin letters is taken: English, or the one name all languages share.
void unityNames(Container& container, std::vector<Track>& tracks) {
  bool labelled = false;
  for (const Track& t : tracks) labelled = labelled || (t.title.size() >= 6 && t.title.find(' ') == std::string::npos && std::isdigit(static_cast<unsigned char>(t.title.back())));
  if (!labelled) return;
  const Entry* entry = container.find("data/resources.assets");
  if (!entry) entry = container.find("Data/resources.assets");
  if (!entry || entry->size < 64 || entry->size > (int64_t(256) << 20)) return;
  auto source = container.open(*entry);
  if (!source) return;
  // (In pieces of four megabytes, each with the beginning of the next, which holds the rest of its last term: such a file
  // may have a quarter of a gigabyte.)
  constexpr size_t kPiece = size_t(4) << 20, kMore = size_t(64) << 10;
  std::vector<uint8_t> d;
  auto le32 = [&](size_t at) { return at + 4 <= d.size() ? int32_t(uint32_t(d[at]) | uint32_t(d[at + 1]) << 8 | uint32_t(d[at + 2]) << 16 | uint32_t(d[at + 3]) << 24) : -1; };
  static const char kKey[] = "MusicName/";
  std::map<std::string, std::string> names;
  for (int64_t base = 0; base < entry->size; base += int64_t(kPiece)) {
  d.resize(size_t(std::min<int64_t>(int64_t(kPiece + kMore), entry->size - base)));
  if (gCancel.load() || !source->read(base, d.data(), d.size())) return;
  for (size_t at = 4; at + sizeof kKey < d.size() && at < kPiece + 4; ++at) {
    if (d[at] != 'M' || std::memcmp(d.data() + at, kKey, sizeof kKey - 1)) continue;
    const int32_t length = le32(at - 4);
    if (length <= int32_t(sizeof kKey - 1) || length > 64 || at + size_t(length) > d.size()) continue;
    const std::string label(reinterpret_cast<const char*>(d.data() + at + sizeof kKey - 1), size_t(length) - (sizeof kKey - 1));
    // The term, its kind and description, then its translations: each a length and that many bytes, kept to fours.
    size_t p = ((at + size_t(length) + 3) & ~size_t(3)) + 8;
    const int32_t count = le32(p);
    if (count < 1 || count > 40) continue;
    p += 4;
    std::string chosen;
    for (int32_t i = 0; i < count; ++i) {
      const int32_t n = le32(p);
      if (n < 0 || n > 512 || p + 4 + size_t(n) > d.size()) break;
      const std::string text(reinterpret_cast<const char*>(d.data() + p + 4), size_t(n));
      p = (p + 4 + size_t(n) + 3) & ~size_t(3);
      bool latin = !text.empty();
      for (size_t k = 0; k < text.size() && latin; ++k) {
        const unsigned char c = static_cast<unsigned char>(text[k]);
        latin = c < 0x80 || (c == 0xC3 || c == 0xC2);  // (accented letters: é, à)
        if (c == 0xC2 || c == 0xC3) ++k;
      }
      if (latin) { chosen = text; break; }
    }
    if (!chosen.empty()) names.emplace(lowerCase(label), chosen);
  }
  }
  if (names.empty()) return;
  for (Track& t : tracks) {
    const auto found = names.find(lowerCase(t.title));
    if (found != names.end()) t.title = found->second;
  }
}

bool saysNothing(const std::string& title) {
  if (title == "single" || title == "STREAM" || title == "stream" || (title.size() > 5 && title.compare(title.size() - 5, 5, "-loop") == 0)) return true;
  if (title.size() != 11 || title[2] != '-') return false;
  return std::all_of(title.begin() + 3, title.end(), [](char c) { return std::isxdigit(static_cast<unsigned char>(c)); });
}

// vgmstream only reports a bank's size after it opens a playable subsong; the first ones may be empty.
int bankLimit(const Entry& entry) {
  for (const char* k : {".awb", ".afs2", ".awx", ".acb", ".nus3bank", ".nub2", ".fsb", ".bank", ".bnk", ".scd"}) if (hasSuffix(entry.path, k)) return 12;
  return 0;
}

bool addXa(Container& container, const Entry& entry, std::vector<Track>& tracks);

// A bank of many sounds, kept in memory while it is listed: each of them is opened by itself.
class MemorySource : public Source {
public:
  static std::shared_ptr<Source> of(const std::shared_ptr<Source>& from) {
    auto kept = std::make_shared<MemorySource>();
    if (from) kept->data_.resize(size_t(from->size()));
    return from && !kept->data_.empty() && from->read(0, kept->data_.data(), kept->data_.size()) ? kept : nullptr;
  }
  int64_t size() const override { return int64_t(data_.size()); }
  bool read(int64_t at, void* out, size_t n) override {
    if (!liesIn(at, n, size())) return false;
    std::memcpy(out, data_.data() + at, n);
    return true;
  }

private:
  std::vector<uint8_t> data_;
};

// A song kept in pieces, one after the other (see readers/ea.cpp). Each is opened when its turn comes.
class PiecesPlayer {
public:
  PiecesPlayer(Container& container, const EaSong& song, bool forever) : song_(song), forever_(forever) {
    const Entry* entry = container.find(song.file);
    file_ = entry ? container.open(*entry) : nullptr;
    if (!file_) return;
    if (!open(0)) return;
    rate_ = lib_->format->sample_rate;
    // Lengths the list did not give.
    for (size_t i = 0; i < song_.pieces.size(); ++i) {
      EaPiece& p = song_.pieces[i];
      if (p.seconds <= 0 && open(i)) p.seconds = double(lib_->format->stream_samples) / rate_;
      starts_.push_back(length_);
      length_ += int64_t(p.seconds * rate_);
    }
    open(0);
  }
  ~PiecesPlayer() { close(); }
  bool ok() const { return lib_ && rate_ > 0 && length_ > 0; }
  int rate() const { return rate_; }
  int64_t position() const { return at_; }
  Track track() const {
    Track t;
    t.sampleRate = rate_;
    t.channels = lib_->format->input_channels > 0 ? lib_->format->input_channels : lib_->format->channels;
    t.samples = length_;
    t.codec = lib_->format->codec_name;
    return t;
  }

  int render(int16_t* stereo, int frames) {
    int done = 0, empty = 0;
    while (done < frames && empty < 8) {
      if (!lib_ || lib_->decoder->done) {
        if (piece_ + 1 >= song_.pieces.size() && !forever_) break;
        ++empty;
        open(piece_ + 1 < song_.pieces.size() ? piece_ + 1 : 0);
        continue;
      }
      const size_t channels = size_t(lib_->format->channels);
      scratch_.resize(size_t(frames - done) * channels);
      if (libvgmstream_fill(lib_, scratch_.data(), frames - done) < 0) {
        close();
        continue;
      }
      const int got = std::max(0, lib_->decoder->buf_samples);
      for (int i = 0; i < got; ++i) {
        const int16_t left = scratch_[size_t(i) * channels];
        stereo[(done + i) * 2] = left, stereo[(done + i) * 2 + 1] = channels > 1 ? scratch_[size_t(i) * channels + 1] : left;
      }
      done += got;
      if (got) empty = 0;
    }
    at_ += done;
    return done;
  }

  void seek(int64_t sample) {
    sample = std::clamp<int64_t>(sample, 0, length_);
    const size_t i = size_t(std::upper_bound(starts_.begin(), starts_.end(), sample) - starts_.begin()) - 1;
    open(i);
    if (lib_ && sample > starts_[i]) libvgmstream_seek(lib_, sample - starts_[i]);
    at_ = sample;
  }

private:
  void close() {
    if (lib_) libvgmstream_free(lib_);
    lib_ = nullptr;
  }
  // Opens piece `i` if it is like the others.
  bool open(size_t i) {
    close();
    piece_ = i;
    const EaPiece& p = song_.pieces[i];
    libstreamfile_t* file = openSource(nullptr, slice(file_, p.offset, p.size), "piece.asf");
    if (!file) return false;
    libvgmstream_config_t cfg = config(false);
    cfg.ignore_loop = true;
    vgmstream_prefer(format_);
    lib_ = libvgmstream_create(file, 0, &cfg);
    vgmstream_prefer(0);
    libstreamfile_close(file);
    if (lib_) format_ = vgmstream_matched();
    if (lib_ && rate_ && lib_->format->sample_rate != rate_) close();
    return lib_ != nullptr;
  }

  EaSong song_;
  bool forever_;
  std::shared_ptr<Source> file_;
  libvgmstream_t* lib_ = nullptr;
  size_t piece_ = 0;
  int rate_ = 0, format_ = 0;
  int64_t at_ = 0, length_ = 0;
  std::vector<int64_t> starts_;
  std::vector<int16_t> scratch_;
};

// How long a sound file is and where it goes round, for the music rules (each asked once).
NxSoundOf nxSounds(Container& container) {
  auto known = std::make_shared<std::map<std::string, NxSound>>();
  return [&container, known](const std::string& path) {
    const auto [it, fresh] = known->emplace(path, NxSound{});
    const Entry* entry = fresh ? container.find(path) : nullptr;
    if (!entry) return it->second;
    libstreamfile_t* file = openEntry(&container, *entry);
    if (!file) return it->second;
    libvgmstream_config_t cfg = config(false);
    libvgmstream_t* lib = libvgmstream_create(file, 0, &cfg);
    libstreamfile_close(file);
    if (!lib) return it->second;
    const auto& f = *lib->format;
    if (f.sample_rate > 0) {
      it->second.rate = f.sample_rate, it->second.seconds = double(f.stream_samples) / f.sample_rate;
      if (f.loop_flag && f.loop_end > f.loop_start) it->second.loopStart = double(f.loop_start) / f.sample_rate, it->second.loopEnd = double(f.loop_end) / f.sample_rate;
    }
    libvgmstream_free(lib);
    return it->second;
  };
}

// A song the game puts together from several files as it plays (readers/nx_bgm.h): each comes in when the rules say so,
// and they sound together.
class NxPlayer : public PackPlayer {
public:
  NxPlayer(Container& container, std::shared_ptr<NxRules> rules, int number, bool forever) : container_(container), rules_(std::move(rules)), number_(number), forever_(forever), sound_(nxSounds(container)) {
    const NxSong song = rules_->song(number, sound_);
    if (song.title.empty()) return;
    rate_ = sound_(song.files.front()).rate;
    length_ = int64_t(song.play * rate_), fade_ = int64_t(song.fade * rate_);
    begin();
  }
  ~NxPlayer() override { stop(); }
  bool ok() const { return rate_ > 0 && length_ > 0; }
  int rate() const override { return rate_; }
  int64_t position() const override { return at_; }
  int64_t length() const override { return forever_ ? -1 : length_; }

  int render(int16_t* stereo, int frames) override {
    int done = 0;
    while (done < frames) {
      if (!forever_ && at_ >= length_) break;
      while (more_ && startOf(next_) <= at_) come(next_, 0), more_ = walk_->next(next_);
      if (!more_ && voices_.empty()) {
        // (Asked to go on for ever, but this one ends.)
        if (!forever_ || !at_) break;
        begin();
        continue;
      }
      int64_t n = frames - done;
      if (more_) n = std::min(n, startOf(next_) - at_);
      if (!forever_) n = std::min(n, length_ - at_);
      mix(stereo + done * 2, int(std::min<int64_t>(n, 4096)));
      n = std::min<int64_t>(n, 4096);
      done += int(n), at_ += n;
    }
    return done;
  }

  void seek(int64_t sample) override {
    sample = std::clamp<int64_t>(sample, 0, forever_ ? std::max(length_, sample) : length_);
    begin();
    // What had come in by then and still sounds.
    while (more_ && startOf(next_) <= sample) {
      const NxSound s = sound_(next_.file);
      const int64_t from = startOf(next_), end = next_.until >= 0 ? int64_t((next_.until + next_.fade) * rate_) : next_.loops ? INT64_MAX : from + int64_t(s.seconds * rate_);
      if (end > sample) come(next_, sample - from);
      more_ = walk_->next(next_);
    }
    at_ = sample;
  }

private:
  struct Voice {
    libvgmstream_t* lib = nullptr;
    int64_t until = -1, fade = 0;
    float volume = 1;
  };
  int64_t startOf(const NxCue& cue) const { return std::llround(cue.start * rate_); }
  void stop() {
    for (Voice& v : voices_) libvgmstream_free(v.lib);
    voices_.clear();
  }
  void begin() {
    stop();
    at_ = 0;
    walk_ = rules_->walk(number_, sound_);
    more_ = walk_ && walk_->next(next_);
  }
  void come(const NxCue& cue, int64_t into) {
    const Entry* entry = container_.find(cue.file);
    libstreamfile_t* file = entry ? openBuffered(container_, *entry) : nullptr;
    if (!file) return;
    libvgmstream_config_t cfg = config(cue.loops);
    Voice v;
    v.lib = libvgmstream_create(file, 0, &cfg);
    libstreamfile_close(file);
    if (!v.lib) return;
    if (v.lib->format->sample_rate != rate_ || v.lib->format->channels < 1) return libvgmstream_free(v.lib);
    if (into > 0) libvgmstream_seek(v.lib, into);
    v.volume = float(cue.volume);
    if (cue.until >= 0) v.until = int64_t(cue.until * rate_), v.fade = std::max<int64_t>(1, int64_t(cue.fade * rate_));
    voices_.push_back(v);
  }
  void mix(int16_t* stereo, int frames) {
    sum_.assign(size_t(frames) * 2, 0.f);
    for (size_t k = 0; k < voices_.size();) {
      Voice& v = voices_[k];
      const size_t channels = size_t(v.lib->format->channels);
      int got = 0;
      bool over = v.until >= 0 && at_ >= v.until + v.fade;
      while (got < frames && !over) {
        if (v.lib->decoder->done) {
          over = true;
          break;
        }
        scratch_.resize(size_t(frames - got) * channels);
        if (libvgmstream_fill(v.lib, scratch_.data(), frames - got) < 0) {
          over = true;
          break;
        }
        const int n = std::max(0, v.lib->decoder->buf_samples);
        if (!n) over = v.lib->decoder->done;
        for (int i = 0; i < n; ++i) {
          float loud = v.volume;
          if (v.until >= 0) {
            const int64_t past = at_ + got + i - v.until;
            if (past > 0) loud *= past >= v.fade ? 0.f : 1.f - float(past) / float(v.fade);
          }
          const float left = scratch_[size_t(i) * channels];
          sum_[size_t(got + i) * 2] += left * loud;
          sum_[size_t(got + i) * 2 + 1] += (channels > 1 ? float(scratch_[size_t(i) * channels + 1]) : left) * loud;
        }
        got += n;
        if (!n && !over) break;
      }
      if (over) {
        libvgmstream_free(v.lib);
        voices_.erase(voices_.begin() + std::ptrdiff_t(k));
      } else {
        ++k;
      }
    }
    for (int i = 0; i < frames; ++i) {
      float end = 1;
      if (!forever_ && fade_ > 0 && at_ + i > length_ - fade_) end = float(length_ - at_ - i) / float(fade_);
      // Above 90% the parts are rounded off instead of cut.
      auto soft = [](float x) {
        const float a = std::fabs(x), knee = 29490.f, room = 32767.f - 29490.f;
        return a <= knee ? x : std::copysign(knee + room * std::tanh((a - knee) / room), x);
      };
      stereo[i * 2] = int16_t(soft(sum_[size_t(i) * 2] * end));
      stereo[i * 2 + 1] = int16_t(soft(sum_[size_t(i) * 2 + 1] * end));
    }
  }

  Container& container_;
  std::shared_ptr<NxRules> rules_;
  int number_;
  bool forever_;
  NxSoundOf sound_;
  std::unique_ptr<NxWalk> walk_;
  NxCue next_;
  bool more_ = false;
  int rate_ = 0;
  int64_t at_ = 0, length_ = 0, fade_ = 0;
  std::vector<Voice> voices_;
  std::vector<int16_t> scratch_;
  std::vector<float> sum_;
};

// Files that songs of this scan are put together from: heard in those, they are listed among the sounds.
thread_local std::set<std::string> tParts;
// And every other piece of such a song: too short to be one, and no tune of its own either.
thread_local std::set<std::string> tLoose;

void addNxSongs(Container& container, const Entry& entry, std::vector<Track>& tracks) {
  // (An update brings its own; the game's first ones still lie beside them. The highest number counts.)
  auto version = [](const std::string& path) { return std::atoi(path.c_str() + path.rfind("bgm.Product.") + 12); };
  for (const Entry& other : container.files()) if (nxRulesFile(other.path) && version(other.path) > version(entry.path)) return;
  const auto rules = NxRules::of(container, entry);
  if (!rules) return;
  const NxSoundOf sound = nxSounds(container);
  for (const std::string& part : rules->parts()) tLoose.insert(part);
  for (const NxSong& song : rules->songs(sound)) {
    Track t;
    t.file = entry.path;
    t.subsong = song.number;
    t.title = song.title;
    t.sampleRate = sound(song.files.front()).rate;
    t.channels = 2;
    t.play = song.play;
    t.loops = song.loopEnd > song.loopStart;
    t.loopStart = int64_t(song.loopStart * t.sampleRate), t.loopEnd = int64_t(song.loopEnd * t.sampleRate);
    t.samples = t.loops ? t.loopEnd : int64_t(song.play * t.sampleRate);
    t.codec = "several files, played by the game's music rules";
    tracks.push_back(std::move(t));
    tParts.insert(song.files.begin(), song.files.end());
  }
}

// Seconds this scan has spent on banks of hundreds of sounds that held no music.
thread_local double tBanks = 0;
// Files of music in pieces that a list spoke for.
thread_local std::set<std::string> tPieces;

// An AIFF file whatever its name ends in.
bool aiffInside(Container& container, const Entry& entry) {
  auto file = container.open(entry);
  uint8_t h[12];
  return file && file->read(0, h, sizeof h) && std::memcmp(h, "FORM", 4) == 0 && (std::memcmp(h + 8, "AIFF", 4) == 0 || std::memcmp(h + 8, "AIFC", 4) == 0);
}

void addStreams(Container& container, const Entry& entry, bool tagged, std::vector<Track>& tracks) {
  if (addXa(container, entry, tracks)) return;
  if (eaList(entry.path)) {
    // Music in pieces (Electronic Arts): each song whole.
    const auto parts = eaParts(container, entry.path);
    const auto songs = parts.empty() ? eaSongs(container, entry.path) : parts;
    std::set<int> numbers;
    for (const EaSong& s : parts) if (s.number > 0) numbers.insert(s.number);
    const bool numbered = !parts.empty() && numbers.size() == parts.size();
    const size_t before = tracks.size();
    for (size_t i = 0; i < songs.size() && !gaveUp(); ++i) {
      tPieces.insert(lowerCase(songs[i].file));
      PiecesPlayer player(container, songs[i], false);
      if (!player.ok()) continue;
      Track track = player.track();
      track.file = entry.path + "/@song~" + (parts.empty() ? "" : "c") + std::to_string(i + 1) + ".eapieces";
      const std::string named = lowerCase(baseName(entry.path)).find("mus_ctrl") == std::string::npos ? tidy(baseName(entry.path)) : "Music";
      track.title = named + (songs.size() > 1 ? " " + std::to_string(numbered ? size_t(songs[i].number) : i + 1) : "");
      if (container.find(track.file)) tracks.push_back(std::move(track));
    }
    if (tracks.size() > before) return;
  }
  int count = 1, format = 0;
  const auto began = Clock::now();
  auto spent = [&] { return std::chrono::duration<double>(Clock::now() - began).count(); };
  bool longOne = false;
  std::shared_ptr<Source> memory;
  struct Count {
    ~Count() { if (*many && !*music) tBanks += time(); }
    const std::function<double()> time;
    const bool *many, *music;
  };
  bool many = false;
  const Count after{spent, &many, &longOne};
  for (int subsong = 1; subsong <= count && subsong <= kMaxSubsongs; ++subsong) {
    // Stopped, or this file has had its time: what it gave so far is kept.
    if (gaveUp()) break;
    // (A level's effects: thousands of clicks and steps. Conflict: Vietnam has fourteen such banks.)
    many = count > 200 && !tagged;
    if (many && !longOne && subsong > 60 && spent() > (tBanks > 30 ? 2 : 12)) {
      // (Batman: Rise of Sin Tzu's songs come after 186 sounds: a look at some of the rest before it is given up.)
      for (int i = 1; i <= 24 && !longOne && !gaveUp(); ++i) {
        libstreamfile_t* file = memory ? openSource(&container, memory, entry.path) : openBuffered(container, entry);
        if (!file) break;
        libvgmstream_config_t cfg = config(false);
        vgmstream_prefer(format);
        libvgmstream_t* lib = libvgmstream_create(file, subsong + int(int64_t(std::min(count, kMaxSubsongs) - subsong) * i / 24), &cfg);
        vgmstream_prefer(0);
        libstreamfile_close(file);
        if (!lib) continue;
        longOne = lib->format->sample_rate > 0 && double(lib->format->stream_samples) / lib->format->sample_rate >= 30;
        libvgmstream_free(lib);
      }
      if (!longOne) break;
    }
    if (subsong == 2 && count > 8 && entry.size <= (64 << 20)) memory = MemorySource::of(container.open(entry));
    libstreamfile_t* file = memory ? openSource(&container, memory, entry.path) : openBuffered(container, entry);
    if (!file) break;
    libvgmstream_config_t cfg = config(false);
    vgmstream_prefer(format);
    libvgmstream_t* lib = libvgmstream_create(file, subsong, &cfg);
    vgmstream_prefer(0);
    libstreamfile_close(file);
    if (lib) format = vgmstream_matched();
    if (!lib) {
      if (subsong == 1) count = bankLimit(entry);
      continue;
    }
    const libvgmstream_format_t& said = *lib->format;
    count = std::max(1, said.subsong_count);
    Track track;
    track.file = entry.path;
    track.subsong = said.subsong_count > 1 ? subsong : 0;
    track.sampleRate = said.sample_rate;
    track.channels = said.input_channels > 0 ? said.input_channels : said.channels;
    track.samples = said.stream_samples;
    track.loops = said.loop_flag && said.loop_end > said.loop_start;
    track.loopStart = said.loop_start;
    track.loopEnd = said.loop_end;
    track.codec = said.codec_name;
    const std::string stream = said.stream_name;
    track.title = tidy(stream.empty() || track.subsong == 0 ? baseName(entry.path) : baseName(stream));
    // (A song found inside a bigger file has only a made-up name; the one it carries itself is better.)
    if (track.subsong == 0 && !stream.empty() && stream != "dummy" && madeUp(entry.path) != std::string::npos && !saysNothing(tidy(baseName(stream))))
      track.title = tidy(baseName(stream));
    // Super Smash Bros. Ultimate's songs are named by a code: a few letters, a number, the game they come from
    // ("a15_sm64_maintheme", "dq01_dq11_hirumanuyuuki", "g01_sfx_maintheme": Star Fox, not sound effects).
    if (extensionOf(entry.path) == "nus3audio") {
      const std::string& s = stream;
      size_t i = 0;
      while (i < s.size() && i < 4 && s[i] >= 'a' && s[i] <= 'z') ++i;
      const size_t letters = i;
      while (i < s.size() && i < letters + 3 && s[i] >= '0' && s[i] <= '9') ++i;
      const size_t digits = i - letters;
      if (i < s.size() && s[i] >= 'a' && s[i] <= 'z') ++i;
      if (letters >= 1 && digits >= 1 && i < s.size() && s[i] == '_') track.about = "bgm/song";
    }
    if (stream.empty() && track.subsong) track.title += " " + std::to_string(track.subsong);
    // Ubisoft: what lies in its banks has numbers for names, or says how its song is put together.
    if (const std::string kind = extensionOf(entry.path); !stream.empty() && kind.size() == 3 && (kind[1] == 'b' || kind[1] == 'm') && std::isdigit(static_cast<unsigned char>(kind[2])) && saysNothing(track.title))
      track.title = plainName(entry.path) + " " + std::to_string(track.subsong);
    libvgmstream_free(lib);
    if (playSeconds(track) >= 30) longOne = true;
    // Harmonix's songs: the name and band from the game's song list.
    if (const std::string kind = extensionOf(entry.path); kind == "mogg" || kind == "vgs") {
      std::string name, artist;
      const std::string low = lowerCase(entry.path);
      if (harmonixSong(container, entry.path, name, artist)) track.title = name, track.artist = artist, track.about = "songs/song";
      // Practice copies at a slower speed (_p70, _p90), the song shop's short previews, the co-op mixes: the same songs
      // again, kept with the sounds.
      const std::string stem = lowerCase(baseName(entry.path));
      const size_t p = stem.rfind("_p");
      const bool slower = p != std::string::npos && stem.size() == p + 4 && std::isdigit(static_cast<unsigned char>(stem[p + 2])) && std::isdigit(static_cast<unsigned char>(stem[p + 3]));
      if (slower || stem.rfind("prev_", 0) == 0 || hasSuffix(stem, "_coop") || hasSuffix(stem, "_preview")) track.about = "sfx/practice";
      else if (low.find("/trainers/") != std::string::npos || low.find("/tutorial/") != std::string::npos || low.find("sync_") != std::string::npos) track.about = "sfx/lesson";  // (practice)
      else if (playSeconds(track) >= 30) track.about = "bgm/" + baseName(entry.path);  // the menus' songs, the credits
    }
    MediaTags tags;
    if (tagged && mediaTags(container.open(entry), tags, false)) {
      if (!tags.title.empty()) track.title = tags.title;
      track.artist = tags.artist, track.album = tags.album, track.number = tags.number;
    }
    tracks.push_back(std::move(track));
  }
}

// ---- CD-ROM XA (PlayStation, CD-i, Saturn) -------------------------------------------------------------------------
// A raw CD file weaves many streams together, sector by sector: music, every spoken line, the films' sound. vgmstream
// finds stream N by walking the whole file, so listing a file of 600 streams walked it 600 times, and on a CHD each
// walk unpacks the disc again: one PlayStation game held a scan up for hours. Here the file is walked once; each
// stream is then handed to vgmstream as a file of its own sectors only, which it reads straight through.
constexpr int64_t kSector = 0x930;

struct XaStream {
  uint32_t info = 0;  // file, channel and coding bytes of its first sector
  bool form2 = false;
  std::vector<uint32_t> sectors;
  std::vector<bool> silent;  // of each sector: nothing at all in it
  int part = 0;              // from 1: a piece of a stream that was several in one; -1: that stream itself, not listed any more
  int block = 0;             // which of the files that were glued together it is from
};
struct XaIndex {
  int64_t start = 0;
  bool whole = true;
  std::vector<XaStream> streams;
};

// vgmstream reads XA only from files named so.
bool xaName(const std::string& path) {
  const std::string kind = extensionOf(path);
  for (const char* k : {"xa", "str", "pxa", "grn", "an2", "no", "", "xai", "ixa", "xap"}) if (kind == k) return true;
  return false;
}

// Where its sectors start; -1 when it is not raw CD sectors.
int64_t xaStart(Source& source) {
  static const uint8_t sync[12] = {0, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0};
  uint8_t head[16];
  if (source.size() < kSector || !source.read(0, head, sizeof head)) return -1;
  if (!std::memcmp(head, sync, sizeof sync)) return 0;
  if (!std::memcmp(head, "RIFF", 4) && !std::memcmp(head + 8, "CDXA", 4) && !std::memcmp(head + 12, "fmt ", 4)) return 0x2c;
  return -1;
}

// Sound data of a sector (18 groups of 128 bytes, the first 16 of each say how to read the rest) that is all zero.
bool xaSilent(const uint8_t* data) {
  static const uint8_t nothing[112] = {};
  for (int group = 0; group < 18; ++group) if (std::memcmp(data + group * 128 + 16, nothing, sizeof nothing)) return false;
  return true;
}

// Some games glue whole files of woven streams together, one behind the other, each as long as its longest stream
// (Neversoft's COMPILED.XA: Tony Hawk's Pro Skater 2 to 4, Spider-Man): one channel is the birds of one level, then the
// traffic of another, then two songs. A new file begins where every channel is silent at once and several start again.
// The streams stay as they are, for whoever has them among their favourites, but it is their pieces that are listed.
void xaUnglue(XaIndex& index) {
  size_t length = 0, all = 0;
  for (const XaStream& s : index.streams) length = std::max(length, s.sectors.size()), all += s.sectors.size();
  std::vector<size_t> woven;
  for (size_t i = 0; i < index.streams.size(); ++i) {
    const XaStream& s = index.streams[i];
    if (s.sectors.size() + 1 >= length && (s.info & 0xFF) == (index.streams[0].info & 0xFF)) woven.push_back(i);
  }
  const int coding = int(index.streams.empty() ? 0 : index.streams[0].info & 0xFF);
  const double second = (((coding >> 2) & 3) ? 18900.0 : 37800.0) * ((coding & 3) ? 2 : 1) / (18 * 28 * (((coding >> 4) & 3) ? 4 : 8));  // sectors of one stream
  if (woven.size() < 3 || length < second * 100 || woven.size() * length * 5 < all * 4) return;
  auto quiet = [&](size_t stream, size_t at) { const auto& s = index.streams[stream].silent; return at >= s.size() || s[at]; };
  std::vector<std::pair<size_t, int>> starts;  // where, and how many begin there
  for (size_t at = 1; at < length; ++at) {
    int begin = 0, on = 0;
    // (Not all to the very sector.)
    for (const size_t i : woven) on += !quiet(i, at - 1), begin += quiet(i, at - 1) && (!quiet(i, at) || !quiet(i, at + 1) || !quiet(i, at + 2));
    // (The longest one of a file may end without any silence. And a last word after a pause is no file of its own.)
    if (begin < 2 || on > 1 || double(at) < second * 20 || double(length - at) < second * 20) continue;
    if (!starts.empty() && double(at - starts.back().first) < second * 20) {
      if (begin > starts.back().second) starts.back() = {at, begin};
    } else {
      starts.push_back({at, begin});
    }
  }
  if (starts.empty()) return;
  std::vector<size_t> borders{0};
  for (const auto& [at, n] : starts) borders.push_back(at);
  borders.push_back(length);
  std::vector<XaStream> pieces;
  for (size_t b = 0; b + 1 < borders.size(); ++b) {
    for (const size_t i : woven) {
      const XaStream& s = index.streams[i];
      size_t from = borders[b], to = std::min(borders[b + 1], s.sectors.size());
      while (from < to && s.silent[from]) ++from;
      while (to > from && s.silent[to - 1]) --to;
      if (double(to - from) < second / 2) continue;
      XaStream piece;
      piece.info = s.info, piece.form2 = s.form2, piece.part = int(pieces.size()) + 1, piece.block = int(b);
      piece.sectors.assign(s.sectors.begin() + long(from), s.sectors.begin() + long(to));
      pieces.push_back(std::move(piece));
    }
  }
  if (pieces.size() <= woven.size()) return;
  for (const size_t i : woven) index.streams[i].part = -1;
  for (XaStream& p : pieces) index.streams.push_back(std::move(p));
}

std::map<std::pair<int, int>, std::string> xaCredits(Container& container);

// Of files glued together some hold songs, others what is heard at places of the game (birds, traffic, a brass band down the
// road). Songs are all about as loud, and places mostly much quieter than that, or nothing but noise: a file whose streams
// are so, or one of which is noise, holds no songs. `music` and `sounds` are what the scan took them for so far.
void xaPlaces(Container& container, std::vector<Track>& music, std::vector<Track>& sounds);

// The streams of a raw CD file, numbered as vgmstream numbers them (xa_read_subsongs); null when it is not one.
std::shared_ptr<XaIndex> xaIndex(Container& container, const Entry& entry) {
  // On a CD-i disc any file may hold sound sectors, whatever its name.
  if (!xaName(entry.path) && std::strcmp(container.format(), "CD-i") != 0) return nullptr;
  const std::string key = "xa|" + entry.path;
  {
    std::lock_guard<std::mutex> lock(container.noteLock);
    const auto found = container.notes.find(key);
    if (found != container.notes.end()) return std::static_pointer_cast<XaIndex>(found->second);
  }
  auto source = container.open(entry);
  if (!source) return nullptr;
  auto index = std::make_shared<XaIndex>();
  index->start = xaStart(*source);
  if (index->start < 0) return nullptr;
  struct Channel {
    uint32_t info = 0;
    int stream = -1;
  };
  std::vector<Channel> channels(128);
  std::vector<uint8_t> block(size_t(kSector) * 64);
  const int64_t size = source->size();
  for (int64_t at = index->start; at + 0x14 <= size && index->whole;) {
    const int64_t take = std::min<int64_t>(int64_t(block.size()), size - at);
    if (gaveUp() || !source->read(at, block.data(), size_t(take))) {
      index->whole = false;
      break;
    }
    for (int64_t in = 0; in + 0x14 <= take; in += kSector) {
      const uint8_t* h = block.data() + in + 0x10;
      const uint8_t channel = h[1], submode = h[2];
      if (channel == 0xFF) continue;  // padding
      if (channel >= channels.size()) {
        // Not XA after all (vgmstream gives the whole file up too).
        index->streams.clear();
        index->whole = false;
        break;
      }
      if ((submode & 0x08) || !(submode & 0x04) || (submode & 0x02)) continue;  // not sound
      const uint32_t info = uint32_t(h[0]) << 24 | uint32_t(h[1]) << 16 | h[3];
      Channel& c = channels[channel];
      if (c.info != info) {
        XaStream stream;
        stream.info = info;
        stream.form2 = submode & 0x20;
        index->streams.push_back(std::move(stream));
        c.info = info;
        c.stream = int(index->streams.size()) - 1;
      }
      if (c.stream >= 0) {
        XaStream& s = index->streams[size_t(c.stream)];
        s.sectors.push_back(uint32_t((at + in - index->start) / kSector));
        s.silent.push_back(in + 0x18 + 18 * 128 <= take && xaSilent(block.data() + in + 0x18));
      }
      if (submode & 0x80) c = Channel{};  // its last sector: the channel's next sound is a new stream
    }
    at += take;
  }
  if (index->whole) xaUnglue(*index);
  for (XaStream& s : index->streams) s.silent = {};
  // A walk that was stopped is not kept: the next one starts afresh.
  if (index->whole) {
    std::lock_guard<std::mutex> lock(container.noteLock);
    container.notes[key] = index;
  }
  return index;
}

// One stream's sectors, one after the other.
class XaView : public Source {
public:
  XaView(std::shared_ptr<Source> file, std::shared_ptr<XaIndex> index, size_t stream)
      : file_(std::move(file)), index_(std::move(index)), sectors_(index_->streams[stream].sectors) {}
  int64_t size() const override { return int64_t(sectors_.size()) * kSector; }
  bool read(int64_t offset, void* destination, size_t length) override {
    if (!liesIn(offset, length, size())) return false;
    auto* out = static_cast<uint8_t*>(destination);
    while (length > 0) {
      const int64_t within = offset % kSector;
      const size_t take = size_t(std::min<int64_t>(int64_t(length), kSector - within));
      if (!file_->read(index_->start + int64_t(sectors_[size_t(offset / kSector)]) * kSector + within, out, take)) return false;
      out += take;
      offset += int64_t(take);
      length -= take;
    }
    return true;
  }

private:
  std::shared_ptr<Source> file_;
  std::shared_ptr<XaIndex> index_;
  const std::vector<uint32_t>& sectors_;
};

// Stream `subsong` (from 1) of a raw CD file as a file of its own; null when the file is not one or has no such stream.
libstreamfile_t* openXa(Container& container, const Entry& entry, int subsong) {
  const auto index = xaIndex(container, entry);
  if (!index || subsong < 1 || size_t(subsong) > index->streams.size()) return nullptr;
  auto source = container.open(entry);
  if (!source) return nullptr;
  // vgmstream takes XA only by name: a CD-i file named otherwise is offered as .xa.
  libstreamfile_t* raw = openSource(&container, std::make_shared<XaView>(std::move(source), index, size_t(subsong - 1)), xaName(entry.path) ? entry.path : entry.path + ".xa");
  libstreamfile_t* buffered = raw ? libstreamfile_open_buffered(raw) : nullptr;
  if (raw && !buffered) libstreamfile_close(raw);
  return buffered;
}

// Lists a raw CD file's streams after one walk through it. False: not such a file, the usual way is to be tried.
// Once it is known to be raw CD sectors the usual way is never gone: that is the one that walks the file per stream.
bool addXa(Container& container, const Entry& entry, std::vector<Track>& tracks) {
  const auto index = xaIndex(container, entry);
  if (!index) return false;
  struct Coding {
    int channels, rate, bits;
    bool ok() const { return channels && rate && bits && !(bits == 8 && channels == 1); }
  };
  auto codingOf = [](const XaStream& stream) {
    const uint8_t c = uint8_t(stream.info);
    return Coding{(c & 3) == 0 ? 1 : (c & 3) == 1 ? 2 : 0, ((c >> 2) & 3) == 0 ? 37800 : ((c >> 2) & 3) == 1 ? 18900 : 0,
                  ((c >> 4) & 3) == 0 ? 4 : ((c >> 4) & 3) == 1 ? 8 : 0};
  };
  // The longest stream is opened for real: a file whose sectors only look like sound is caught here.
  // (Or the next: Ace Combat 2's longest begins with a silence that vgmstream takes for no sound at all.)
  std::vector<size_t> longest;
  for (size_t i = 0; i < index->streams.size(); ++i) if (codingOf(index->streams[i]).ok()) longest.push_back(i);
  std::stable_sort(longest.begin(), longest.end(), [&](size_t a, size_t b) { return index->streams[a].sectors.size() > index->streams[b].sectors.size(); });
  std::string codec;
  if (longest.empty()) return true;
  const auto credits = std::any_of(index->streams.begin(), index->streams.end(), [](const XaStream& s) { return s.part > 0; }) ? xaCredits(container) : std::map<std::pair<int, int>, std::string>();
  for (size_t n = 0; n < longest.size() && n < 12 && codec.empty(); ++n) if (libstreamfile_t* file = openXa(container, entry, int(longest[n]) + 1)) {
    if (std::getenv("XASAY")) std::fprintf(stderr, "xa %s: %zu streams, trying %zu (%zu sectors, info %08x)\n", entry.path.c_str(), index->streams.size(), longest[n], index->streams[longest[n]].sectors.size(), index->streams[longest[n]].info);
    libvgmstream_config_t cfg = config(false);
    if (libvgmstream_t* lib = libvgmstream_create(file, 0, &cfg)) {
      codec = lib->format->codec_name;
      libvgmstream_free(lib);
    }
    libstreamfile_close(file);
  }
  if (codec.empty()) return true;
  for (size_t i = 0; i < index->streams.size() && i < size_t(kMaxSubsongs); ++i) {
    const XaStream& stream = index->streams[i];
    const Coding coding = codingOf(stream);
    // Under three sectors is a click, and vgmstream cannot tell it is XA.
    if (!coding.ok() || stream.sectors.size() < 3 || stream.part < 0) continue;
    const int channels = coding.channels, rate = coding.rate, bits = coding.bits;
    Track track;
    track.file = entry.path;
    track.subsong = index->streams.size() > 1 ? int(i) + 1 : 0;
    track.sampleRate = rate;
    track.channels = channels;
    track.samples = int64_t(stream.sectors.size()) * (28 * (bits == 8 ? 4 : 8) / channels) * (stream.form2 ? 18 : 16);
    track.codec = codec;
    char name[16];
    std::snprintf(name, sizeof name, "%04x", unsigned(stream.info >> 16));
    track.title = track.subsong ? std::string(name) : tidy(baseName(entry.path));
    // (Sixteen digits: they are called "Song 1", "Sound 1" and so on in the end.)
    char piece[24];
    std::snprintf(piece, sizeof piece, "%08x%08x", unsigned(stream.part), unsigned(stream.info >> 16));
    if (stream.part > 0) track.title = piece;
    if (const auto named = credits.find({stream.block, int(stream.info >> 16 & 0xFF)}); stream.part > 0 && named != credits.end()) track.title = named->second;
    tracks.push_back(std::move(track));
  }
  return true;
}

void xaPlaces(Container& container, std::vector<Track>& music, std::vector<Track>& sounds) {
  struct Block {
    std::vector<float> gains;
    bool noise = false;
  };
  std::map<std::string, std::map<int, Block>> files;
  const auto blockOf = [&](const Track& t) {
    const Entry* entry = t.subsong && t.codec.rfind("CD-ROM XA", 0) == 0 ? container.find(t.file) : nullptr;
    const auto index = entry ? xaIndex(container, *entry) : nullptr;
    return index && t.subsong <= int(index->streams.size()) && index->streams[size_t(t.subsong) - 1].part > 0 ? index->streams[size_t(t.subsong) - 1].block : -1;
  };
  for (const auto* list : {&music, &sounds}) {
    for (const Track& t : *list) {
      const int block = t.tone != 0 && t.play >= 60 ? blockOf(t) : -1;
      if (block < 0) continue;
      Block& b = files[t.file][block];
      b.gains.push_back(t.gain);
      b.noise |= t.tone > kNoise;
    }
  }
  std::map<std::string, std::set<int>> places;
  for (auto& [file, blocks] : files) {
    float songs = 0;
    for (auto& [n, b] : blocks) {
      std::sort(b.gains.begin(), b.gains.end());
      const float middle = b.gains[b.gains.size() / 2];
      if (std::getenv("XASAY")) std::fprintf(stderr, "xa %s, file %d: %zu streams, gain %.2f to %.2f, middle %.2f%s\n", file.c_str(), n, b.gains.size(), b.gains[0], b.gains.back(), middle, b.noise ? ", noise" : "");
      if (!b.noise && b.gains.size() >= 3 && (!songs || middle < songs)) songs = middle;
    }
    if (songs) for (const auto& [n, b] : blocks) if (b.noise || b.gains[b.gains.size() / 2] > songs * 1.6f) places[file].insert(n);
  }
  for (size_t i = 0; i < music.size();) {
    const auto found = places.find(music[i].file);
    if (found == places.end() || !found->second.count(blockOf(music[i]))) { ++i; continue; }
    music[i].music = music[i].jingle = false;
    sounds.push_back(std::move(music[i])), music.erase(music.begin() + int64_t(i));
  }
}

// Tony Hawk's Pro Skater 2 plays its songs while it thanks for them: the text of its credits says which piece of the glued
// file that is, and what it is called ("@M2,6 … {'No Cigar'} performed by MILLENCOLIN"): the glued file and the channel.
std::map<std::pair<int, int>, std::string> xaCredits(Container& container) {
  std::map<std::pair<int, int>, std::string> names;
  const Entry* entry = container.find("CD.WAD");
  const auto file = entry && entry->size <= (int64_t(100) << 20) ? container.open(*entry) : nullptr;
  if (!file) return names;
  constexpr size_t kBlock = 1 << 20, kOver = 512;
  std::vector<uint8_t> data(kBlock + kOver);
  for (int64_t at = 0; at < entry->size; at += int64_t(kBlock)) {
    const size_t take = size_t(std::min<int64_t>(int64_t(data.size()), entry->size - at));
    if (gaveUp() || !file->read(at, data.data(), take)) break;
    const uint8_t* end = data.data() + take;
    for (const uint8_t* p = data.data(); (p = std::find(p, end, uint8_t('@'))) + 64 < end && p < data.data() + kBlock; ++p) {
      if (p[1] != 'M' || p[2] < '0' || p[2] > '9' || p[3] != ',' || p[4] < '0' || p[4] > '9') continue;
      const uint8_t* open = p + 5;
      while (open < end && (*open == '\r' || *open == '\n' || *open == ' ')) ++open;
      if (end - open < 4 || open[0] != '{' || open[1] != '\'') continue;
      static const uint8_t close[2] = {'\'', '}'};
      const uint8_t* stop = std::search(open + 2, std::min(end, open + 80), close, close + 2);
      const std::string title(open + 2, stop);
      if (stop == std::min(end, open + 80) || title.empty() || std::any_of(title.begin(), title.end(), [](char c) { return static_cast<unsigned char>(c) < 32; })) continue;
      names.emplace(std::pair(p[2] - '0', p[4] - '0'), title);
    }
  }
  return names;
}

// "track2" before "track10".
bool before(const std::string& a, const std::string& b) {
  auto digit = [](const std::string& s, size_t at) { return at < s.size() && std::isdigit(static_cast<unsigned char>(s[at])); };
  size_t i = 0, j = 0;
  while (i < a.size() && j < b.size()) {
    if (digit(a, i) && digit(b, j)) {
      while (i < a.size() && a[i] == '0') ++i;
      while (j < b.size() && b[j] == '0') ++j;
      size_t x = i, y = j;
      while (digit(a, x)) ++x;
      while (digit(b, y)) ++y;
      if (x - i != y - j) return x - i < y - j;
      const int order = a.compare(i, x - i, b, j, y - j);
      if (order) return order < 0;
      i = x, j = y;
    } else {
      const int p = std::tolower(static_cast<unsigned char>(a[i])), q = std::tolower(static_cast<unsigned char>(b[j]));
      if (p != q) return p < q;
      ++i, ++j;
    }
  }
  return a.size() - i < b.size() - j;
}

// A file's finger print: its length and a piece from its middle.
uint64_t printOf(Container& container, const std::string& path, std::map<std::string, uint64_t>& known) {
  const auto found = known.find(path);
  if (found != known.end()) return found->second;
  uint64_t hash = 1469598103934665603u;
  const Entry* entry = container.find(path);
  auto source = entry ? container.open(*entry) : nullptr;
  uint8_t piece[4096];
  if (source && source->size() > int64_t(sizeof piece) && source->read((source->size() / 2) & ~int64_t(15), piece, sizeof piece)) {
    for (uint8_t b : piece) hash = (hash ^ b) * 1099511628211u;
    hash ^= uint64_t(source->size());
  } else {
    hash = std::hash<std::string>()(path);
  }
  return known[path] = hash;
}

// Is it kept in an archive (and not a file of the disc itself)?
bool insideFile(Container& container, const std::string& path) {
  for (size_t at = path.find('/'); at != std::string::npos; at = path.find('/', at + 1)) if (container.find(path.substr(0, at))) return true;
  return false;
}

// The Dreamcast's songs kept as notes: sequence banks (dc_msb.cpp) and AM2's packs (dc_dtpk.cpp).
bool addNotes(Container& container, const Entry& entry, const std::vector<MsbSong>& songs, std::vector<Track>& tracks) {
  // (Shenmue has a tune again in the file of each place where it is heard. It is listed once.)
  std::shared_ptr<std::map<uint64_t, std::string>> known;
  {
    std::lock_guard lock(container.noteLock);
    auto& note = container.notes["tunes listed"];
    if (!note) note = std::make_shared<std::map<uint64_t, std::string>>();
    known = std::static_pointer_cast<std::map<uint64_t, std::string>>(note);
  }
  for (const MsbSong& song : songs) {
    const std::string here = entry.path + "#" + std::to_string(song.number);
    if (song.notes && known->emplace(song.notes, here).first->second != here) continue;
    Track track;
    track.file = entry.path;
    track.subsong = song.number + 1;
    track.title = tidy(baseName(entry.path)) + (song.place.empty() ? "" : " " + song.place);
    track.sampleRate = MsbPlayer::kRate;
    track.channels = 2;
    track.samples = song.length;
    track.loops = song.loopEnd > song.loopStart && song.loopStart >= 0;
    track.loopStart = song.loopStart, track.loopEnd = song.loopEnd;
    const bool cube = container.find("&&systemdata/main.dol");
    track.codec = cube ? "GameCube sequence" : "Dreamcast sequence";
    track.about = song.music ? "music" : song.maybe ? cube ? "music/once" : "" : "sfx/sequence";
    tracks.push_back(std::move(track));
  }
  return !songs.empty();
}

// The names of the other side of a file called `a` ("theme_l" and "theme_r", "theme.left" and "theme.right", "themeL" and
// "themeR", "theme-0" and "theme-1"). sure: 2 when it says so in words or letters, 1 when only a number says it; title: the name without the mark.
struct OtherSide { std::string file, title; int sure = 0; };
std::vector<OtherSide> otherSides(const std::string& a) {
  std::vector<OtherSide> out;
  const size_t slash = a.rfind('/') + 1;
  static const struct { const char *left, *right; int sure; } marks[] = {{"left", "right", 2}, {"Left", "Right", 2}, {"LEFT", "RIGHT", 2}, {"l", "r", 2}, {"L", "R", 2}, {"0", "1", 1}};
  for (const auto& mark : marks) {
    const std::string left = mark.left, right = mark.right;
    for (size_t at = a.rfind(left); at != std::string::npos && at > slash; at = a.rfind(left, at - 1)) {
      const char before = a[at - 1], after = at + left.size() < a.size() ? a[at + left.size()] : '.';
      const bool apart = std::strchr(" _-.", before) || (mark.sure == 2 && std::isupper(static_cast<unsigned char>(left[0])) && (std::islower(static_cast<unsigned char>(before)) || std::isdigit(static_cast<unsigned char>(before))));
      if (!apart || !std::strchr(" _-.", after)) continue;
      std::string title = a.substr(slash, at - slash);
      while (title.size() > 1 && std::strchr(" _-.", title.back())) title.pop_back();
      out.push_back({a.substr(0, at) + right + a.substr(at + left.size()), title, mark.sure});
    }
  }
  return out;
}

// How alike two songs of one length are, over their first half a minute: the loudness of each twentieth of a second, and
// the sound itself, sample by sample (two sides of one recording share whatever stands in the middle).
std::pair<double, double> sidesAlike(Container& container, const Track& a, const Track& b) {
  const Listening here;
  Player one(container, a, false), two(container, b, false);
  if (!one.ok() || !two.ok() || one.sampleRate() != two.sampleRate()) return {0, 0};
  const int slice = std::max(1, one.sampleRate() / 20);
  std::vector<int16_t> x(size_t(slice) * 2), y(x.size());
  auto fill = [&](Player& p, std::vector<int16_t>& to) {
    int have = 0;
    while (have < slice) {
      const int more = p.render(to.data() + size_t(have) * 2, slice - have);
      if (more <= 0) return false;
      have += more;
    }
    return true;
  };
  double xy = 0, xx = 0, yy = 0;
  std::vector<double> loudX, loudY;
  for (int i = 0; i < 600 && fill(one, x) && fill(two, y); ++i) {
    double ex = 0, ey = 0;
    for (size_t k = 0; k < x.size(); k += 2) {
      const double l = x[k] / 32768.0, r = y[k] / 32768.0;
      xy += l * r, ex += l * l, ey += r * r;
    }
    xx += ex, yy += ey;
    loudX.push_back(std::log10(ex / slice + 1e-7)), loudY.push_back(std::log10(ey / slice + 1e-7));
  }
  if (loudX.size() < 60 || xx <= 0 || yy <= 0) return {0, 0};
  double mx = 0, my = 0, a2 = 0, b2 = 0, ab = 0;
  for (size_t i = 0; i < loudX.size(); ++i) mx += loudX[i], my += loudY[i];
  mx /= double(loudX.size()), my /= double(loudX.size());
  for (size_t i = 0; i < loudX.size(); ++i) a2 += (loudX[i] - mx) * (loudX[i] - mx), b2 += (loudY[i] - my) * (loudY[i] - my), ab += (loudX[i] - mx) * (loudY[i] - my);
  return {a2 > 0 && b2 > 0 ? ab / std::sqrt(a2 * b2) : 0, xy / std::sqrt(xx * yy)};
}

// Songs a game keeps as two, one for each side: two files that say so in their names, two songs of one file, or two
// pieces of a bigger one behind each other, in one channel and equally long to the sample. Whether they belong together
// is heard from the longest pairs of each kind; then all of that kind are joined.
void joinHalves(Container& container, std::vector<Track>& tracks) {
  struct Pair { size_t left = 0, right = 0; int kind = 0; std::string title; bool sure = true; };  // 0 names that say so, 1 numbers, 2 one file, 3 pieces
  // (`near`: not to the sample, when their names say that they belong together.)
  auto fits = [&](const Track& a, const Track& b, bool near = false) {
    return a.channels == 1 && b.channels == 1 && a.sampleRate == b.sampleRate && a.sampleRate > 0 && (a.samples == b.samples || (near && !a.loops && !b.loops && std::abs(a.samples - b.samples) < a.sampleRate)) &&
           a.loopStart == b.loopStart && a.loopEnd == b.loopEnd && double(a.samples) / a.sampleRate >= 5 && a.file.find(kBothSides) == std::string::npos && b.file.find(kBothSides) == std::string::npos;
  };
  std::vector<Pair> pairs;
  std::vector<bool> taken(tracks.size());
  auto take = [&](size_t i, size_t k, int kind, const std::string& title) { pairs.push_back({i, k, kind, title}), taken[i] = taken[k] = true; };
  // (Sound without a head has a name of its own inside its file, "theme_L.VB/@0-…genh": the file's name counts when that is all it holds.)
  auto whole = [](const Track& t) { return t.file.substr(0, madeUp(t.file, true)); };
  std::map<std::string, std::vector<size_t>> alone;
  for (size_t i = 0; i < tracks.size(); ++i) alone[whole(tracks[i])].push_back(i);
  for (const auto& [file, list] : alone) {
    if (list.size() != 1 || tracks[list[0]].channels != 1 || tracks[list[0]].subsong > 1 || taken[list[0]]) continue;
    for (const OtherSide& other : otherSides(file)) {
      const auto found = alone.find(other.file);
      if (found == alone.end() || found->second.size() != 1 || taken[found->second[0]] || !fits(tracks[list[0]], tracks[found->second[0]], other.sure == 2)) continue;
      take(list[0], found->second[0], other.sure == 2 ? 0 : 1, other.title);
      break;
    }
  }
  // (Pieces not quite of one length, second round: each such pair has to be heard.)
  for (int round = 0; round < 2; ++round) for (size_t i = 0; i + 1 < tracks.size(); ++i) {
    const Track &a = tracks[i], &b = tracks[i + 1];
    if (taken[i] || taken[i + 1]) continue;
    if (round == 0 ? !fits(a, b) : a.channels != 1 || b.channels != 1 || a.loops || b.loops || a.sampleRate != b.sampleRate || a.sampleRate <= 0 || std::min(a.samples, b.samples) < 15 * int64_t(a.sampleRate) ||
                                   std::abs(a.samples - b.samples) > std::min<int64_t>(6 * int64_t(a.sampleRate), a.samples / 16)) continue;
    if (round == 0 && a.file == b.file && a.subsong > 0 && b.subsong == a.subsong + 1 && !a.notes) { take(i, i + 1, 2, a.title); continue; }
    const size_t mark = madeUp(a.file), other = madeUp(b.file);
    RawSound l, r;
    if (mark != std::string::npos && mark == other && a.file.compare(0, mark, b.file, 0, mark) == 0 && hasSuffix(a.file, ".genh") && hasSuffix(b.file, ".genh") && rawFrom(a.file.substr(mark + 2), l) && rawFrom(b.file.substr(mark + 2), r) &&
        l.codec == 'p' && r.codec == 'p' && !l.period && !r.period && (l.size == r.size || round == 1) && r.offset - l.offset >= l.size &&
        r.offset - l.offset < l.size + ((r.offset - l.offset) % 32768 == 0 ? 524288 : 65536)) take(i, i + 1, 3, a.title), pairs.back().sure = round == 0;
  }
  if (pairs.empty()) return;
  bool join[4] = {false, false, false, false};
  for (int kind = 0; kind < 4; ++kind) {
    std::vector<const Pair*> of;
    for (const Pair& p : pairs) if (p.kind == kind && p.sure) of.push_back(&p);
    std::stable_sort(of.begin(), of.end(), [&](const Pair* a, const Pair* b) { return tracks[a->left].samples > tracks[b->left].samples; });
    if (of.size() > 7) of.resize(7);
    std::vector<double> loud, same;
    for (const Pair* p : of) {
      if (gCancel.load() || scanStopped()) return;
      allow(30 << 20);
      const auto [l, s] = sidesAlike(container, tracks[p->left], tracks[p->right]);
      loud.push_back(l), same.push_back(s);
    }
    if (loud.empty()) continue;
    std::sort(loud.begin(), loud.end()), std::sort(same.begin(), same.end());
    const double l = loud[loud.size() / 2], s = same[same.size() / 2];
    // (Two songs of one length, or a song with and without its singer, have to be told from two sides: the less the names say, the surer the sound has to be.)
    join[kind] = kind == 0 ? l >= 0.35 : l >= 0.7 && s >= 0.4 && (loud.size() > 1 || l >= 0.85);
    if (std::getenv("HALVESSAY")) std::fprintf(stderr, "halves kind %d: %zu pairs, loudness %.2f, sound %.2f: %s\n", kind, size_t(std::count_if(pairs.begin(), pairs.end(), [&](const Pair& p) { return p.kind == kind; })), l, s, join[kind] ? "joined" : "left");
  }
  std::vector<bool> gone(tracks.size());
  for (const Pair& p : pairs) {
    if (!join[p.kind]) continue;
    if (!p.sure) {
      if (gCancel.load() || scanStopped()) return;
      allow(30 << 20);
      const auto [l, s] = sidesAlike(container, tracks[p.left], tracks[p.right]);
      if (std::getenv("HALVESSAY")) std::fprintf(stderr, "halves of unequal length, %s: loudness %.2f, sound %.2f\n", tracks[p.left].title.c_str(), l, s);
      if (l < 0.7 || s < 0.3) continue;
    }
    Track& t = tracks[p.left];
    const Track& right = tracks[p.right];
    gone[p.right] = true;
    if (p.kind == 3) {
      const size_t mark = madeUp(t.file);
      RawSound l, r;
      if (!rawFrom(t.file.substr(mark + 2), l) || !rawFrom(right.file.substr(mark + 2), r)) { gone[p.right] = false; continue; }
      l.block = int(r.offset - l.offset), l.size = int64_t(l.block) + r.size, l.channels = 2, l.count = std::min(t.samples, right.samples), l.guessed = hasSuffix(t.file, "g.genh");
      const std::string about = t.about;
      t = rawTrack(t.file.substr(0, mark), l, t.title);
      t.about = about;
    } else {
      // (What lies inside the right file is written with a bar: one song, one name.)
      std::string other = p.kind == 2 ? "+1." + extensionOf(t.file) : right.file.substr(whole(right).rfind('/') + 1);
      std::replace(other.begin(), other.end(), '/', '|');
      if (right.samples < t.samples && !t.loops) t.samples = right.samples;
      t.file += kBothSides + other;
      t.channels = 2;
      if (p.kind != 2 && !p.title.empty() && t.title.size() > p.title.size() && lowerCase(t.title.substr(0, p.title.size())) == lowerCase(tidy(p.title))) t.title.resize(p.title.size());
    }
    t.play = playSeconds(t);
  }
  size_t at = 0;
  for (size_t i = 0; i < tracks.size(); ++i) {
    if (gone[i]) continue;
    if (at != i) tracks[at] = std::move(tracks[i]);
    ++at;
  }
  tracks.resize(at);
}

} // namespace

// A sound file found inside another one (carve.cpp): a stream, or the Dreamcast's notes with their instruments.
void addCarved(Container& container, const Entry& found, const std::string& title, std::vector<Track>& tracks) {
  if (!msbFile(found.path) || !isDreamcast(container)) return addStreams(container, found, false, tracks);
  const size_t from = tracks.size();
  addNotes(container, found, msbSongs(container, found), tracks);
  for (size_t i = from; i < tracks.size(); ++i) tracks[i].title = title + (tracks.size() - from > 1 ? "-" + std::to_string(i - from + 1) : "");
}

// A Saturn disc with Sega's sound driver: its songs, played by the driver itself (saturn_music.cpp).
void addSaturn(Container& container, std::vector<Track>& tracks) {
  for (const SaturnSong& song : saturnSongs(container, [] { return gCancel.load() || scanStopped(); })) {
    Track track;
    track.file = song.path();
    track.title = song.title;
    track.sampleRate = SaturnPlayer::kRate;
    track.channels = 2;
    track.samples = song.length;
    track.loops = song.loopEnd > song.loopStart && song.loopStart >= 0;
    track.loopStart = song.loopStart;
    track.loopEnd = song.loopEnd;
    track.codec = "Saturn sequence";
    // (A bank of one song is a piece of music; effects come by the dozen to a bank.)
    if (song.songs == 1) track.about = "music";
    tracks.push_back(std::move(track));
  }
}

void scanCancel(bool stop) { gCancel.store(stop); }
void scanThread(bool on, std::shared_ptr<std::atomic<bool>> stop) {
  tScan = on;
  tEpoch = gEpoch.load();
  tStop = on ? std::move(stop) : nullptr;
}
void scanAbandon() { ++gEpoch; }
thread_local const std::function<bool()>* tAsk = nullptr;
thread_local std::chrono::steady_clock::time_point tAsked;
thread_local bool tSaid = false;
StopAsk::StopAsk(const std::function<bool()>& stop) { tAsk = &stop, tAsked = {}, tSaid = false; }
StopAsk::~StopAsk() { tAsk = nullptr; }
bool scanStopped() {
  if (tScan && toldToStop()) return true;
  if (!tAsk) return false;
  if (tSaid) return true;
  const auto now = std::chrono::steady_clock::now();
  if (now - tAsked < std::chrono::milliseconds(100)) return false;
  tAsked = now;
  return tSaid = (*tAsk)();
}
int scanCutShort() { return tLimit.cut; }

std::string songLevels(Container& container, int songs, int seconds) {
  const Solution* known = solutionFor(container);
  std::vector<Track> tracks;
  if (!known || !followSolution(container, *known, tracks)) return "not known";
  std::erase_if(tracks, [](const Track& t) { return t.title.rfind("Sound", 0) == 0; });
  std::string out = std::to_string(tracks.size()) + " songs:";
  for (int i = 0; i < songs && i < int(tracks.size()); ++i) {
    const Track& t = tracks[size_t(i) * tracks.size() / size_t(std::min<int>(songs, int(tracks.size())))];
    const Heard heard = listen(container, t, seconds);
    char text[32];
    std::snprintf(text, sizeof text, heard.silent ? " silent" : " %.2f", double(heard.gain));
    out += text;
  }
  return out;
}

std::vector<size_t> silentSongs(Container& container, const std::vector<Track>& tracks, int seconds) {
  std::vector<size_t> out;
  for (size_t i = 0; i < tracks.size(); ++i)
    if (tracks[i].music && chipSongPath(tracks[i].file) && listen(container, tracks[i], 5).silent && listen(container, tracks[i], seconds).silent) out.push_back(i);
  return out;
}

std::vector<std::string> gluedFiles(Container& container) {
  std::vector<std::string> out;
  const std::vector<Entry> files = container.files();
  for (const Entry& e : files) {
    const auto index = e.size >= (int64_t(16) << 20) ? xaIndex(container, e) : nullptr;
    if (!index) continue;
    int pieces = 0, all = 0;
    for (const XaStream& s : index->streams) if (s.part > 0) ++pieces, all = std::max(all, s.block + 1);
    if (!pieces) continue;
    std::string line = e.path + "\t" + std::to_string(pieces) + " pieces of " + std::to_string(all) + " files:";
    for (const XaStream& s : index->streams) if (s.part > 0) line += " " + std::to_string(s.block) + "/" + std::to_string(s.info >> 16 & 0xFF) + "=" + std::to_string(s.sectors.size());
    out.push_back(line);
  }
  return out;
}

static std::vector<Track> scanWith(Container& container, bool album, const std::function<bool(int done, int total)>& step, const Solution* known);
static void moveByHand(Container& container, std::vector<Track>& music, std::vector<Track>& sounds);
static void moveByHand(const std::vector<Moved>& moves, Container* container, std::vector<Track>& music, std::vector<Track>& sounds);

static std::atomic<bool> gAnswers{true};
void useAnswers(bool on) { gAnswers = on; }

// The finished list, for a game that was scanned before on the PC: nothing of it is searched, played or measured again.
static bool answered(Container& container, std::vector<Track>& tracks) {
  if (!gAnswers || !usingSolutions()) return false;
  std::vector<Track> all;
  if (!answerFor(knownPrint(container), all)) return false;
  std::vector<Track> music, sounds;
  for (Track& t : all) (t.music ? music : sounds).push_back(std::move(t));
  moveByHand(container, music, sounds);
  music.insert(music.end(), std::make_move_iterator(sounds.begin()), std::make_move_iterator(sounds.end()));
  tracks = std::move(music);
  return true;
}

// The same without the game at hand: what a newer database says of a game that was scanned before.
bool answerOf(const std::string& print, std::vector<Track>& tracks) {
  std::vector<Track> all;
  if (!answerFor(print, all)) return false;
  std::vector<Track> music, sounds;
  for (Track& t : all) (t.music ? music : sounds).push_back(std::move(t));
  moveByHand(movedOf(print), nullptr, music, sounds);
  music.insert(music.end(), std::make_move_iterator(sounds.begin()), std::make_move_iterator(sounds.end()));
  tracks = std::move(music);
  return true;
}

int gameKnown(Container& container) {
  if (gAnswers && usingSolutions() && answerFor(knownPrint(container), nullptr)) return 3;
  const Solution* known = solutionFor(container);
  return !known ? 0 : known->kin ? 1 : 2;
}

// What a game inside another is called: as the cartridge or the small disc's banner says itself, else as its file is named.
static std::string innerTitle(Container& container, const std::string& path, Container& game) {
  const size_t mark = path.find(kInnerGame);
  if (const Entry* banner = game.find("opening.bnr"); banner && banner->size >= 0x18A0) {
    char text[65] = {};
    const auto source = game.open(*banner);
    for (const int64_t at : {0x1860, 0x1820}) {
      if (!source || !source->read(at, text, at == 0x1860 ? 64 : 32)) continue;
      std::string said;
      for (const char* p = text; *p && p < text + 64; ++p) said += *p == '\n' || *p == '\r' ? ' ' : uint8_t(*p) == 0x99 ? ' ' : uint8_t(*p) >= 127 ? ' ' : *p;
      while (said.find("  ") != std::string::npos) said.erase(said.find("  "), 1);
      while (!said.empty() && uint8_t(said.back()) <= ' ') said.pop_back();
      if (said.size() > 2) return said;
      std::memset(text, 0, sizeof text);
    }
  }
  std::string name = stemOf(path.substr(0, mark));
  const std::string kind = extensionOf(path);
  const Entry* entry = kind == "n64" || kind == "z64" ? container.find(path.substr(0, mark)) : nullptr;
  char own[21] = {};
  if (const auto source = entry ? container.open(*entry) : nullptr; source && source->read(0x20, own, 20)) name = own;
  std::replace(name.begin(), name.end(), '_', ' ');
  while (!name.empty() && uint8_t(name.back()) <= ' ') name.pop_back();
  return name;
}

// The games inside this one (readers.h), each read as the game it is; its songs get that path before their own, and its name as their album: "\xC2\xA7" before it
// tells the app that it is a heading. A game whose songs are all those of one before it is left out (Ocarina of Time beside its Master Quest).
static void addInnerGames(Container& container, const Solution* known, const std::function<bool(int done, int total)>& step, std::vector<Track>& tracks) {
  std::vector<std::string> games;
  if (known) for (const std::string& way : known->where) { if (std::string path = innerWay(way); !path.empty()) games.push_back(std::move(path)); }
  else games = innerGames(container);
  if (games.empty()) return;
  int cut = tLimit.cut;
  const bool alone = std::none_of(tracks.begin(), tracks.end(), [](const Track& t) { return t.music; });
  std::map<std::string, std::string> had;
  for (const std::string& path : games) {
    if (scanStopped()) return;
    std::string inside;
    const auto game = innerGame(container, path + "/", inside);
    if (!game) continue;
    std::vector<Track> own = scanAlbum(*game, false, step);
    cut += tLimit.cut;
    std::string print;
    for (const Track& t : own) if (t.music) print += std::to_string(t.subsong) + ":" + std::to_string(int(t.play * 10)) + " ";
    // (Around a cartridge: the machine's own click sounds are left out, and a film beside it goes under the cartridge's name.)
    std::set<std::string> within;
    for (const Track& t : own) if (t.album.rfind("\xC2\xA7", 0) == 0) within.insert(t.album);
    if (!within.empty() && path.ends_with(".vc")) std::erase_if(own, [](const Track& t) { return t.album.rfind("\xC2\xA7", 0) != 0; });
    if (own.empty()) continue;
    // (A cartridge that is a file of its own was already read as one of the disc's files: each song once, under the game's name.)
    if (const size_t whole = path.find("/@game~0-0."); !known && whole != std::string::npos) {
      std::erase_if(tracks, [&](const Track& t) { return t.file == path.substr(0, whole) && t.file.find("/@") == std::string::npos; });
    }
    const Solution* named = solutionFor(*game);
    const std::string title = within.size() == 1 ? *within.begin() : "\xC2\xA7" + (named && !named->title.empty() ? named->title : innerTitle(container, path, *game));
    if (!print.empty()) {
      const auto [there, first] = had.emplace(print, title);
      if (!first) {
        // (The shorter of their names stands over them: "Ocarina of Time", not "Ocarina of Time - Master Quest".)
        if (title.size() < there->second.size() && there->second.rfind(title, 0) == 0) {
          for (Track& t : tracks) if (t.album == there->second) t.album = title;
          there->second = title;
        }
        continue;
      }
    }
    for (Track& t : own) {
      t.file = path + "/" + t.file;
      if (t.album.rfind("\xC2\xA7", 0) != 0) t.album = title;
      tracks.push_back(std::move(t));
    }
  }
  // (One game and nothing beside it, as in the Classic NES Series: it needs no heading.)
  if (std::set<std::string> names; alone) {
    for (const Track& t : tracks) if (t.album.rfind("\xC2\xA7", 0) == 0) names.insert(t.album);
    if (names.size() == 1) for (Track& t : tracks) t.album.clear();
  }
  tLimit.cut = cut;
  std::stable_partition(tracks.begin(), tracks.end(), [](const Track& t) { return t.music; });
}

// For the PC tool: the game itself is searched afresh, but a known game inside it is not.
static std::atomic<bool> gFresh{false};
void scanFresh(bool on) { gFresh = on; }

std::vector<Track> scanAlbum(Container& container, bool album, const std::function<bool(int done, int total)>& step) {
  static thread_local int tDepth = 0;
  struct Deeper { Deeper() { ++tDepth; } ~Deeper() { --tDepth; } } deeper;
  const bool fresh = gFresh && tDepth == 1;
  if (std::vector<Track> ready; !album && !fresh && answered(container, ready)) {
    tLimit.cut = 0;
    return ready;
  }
  // Found before: only what the database names is opened, and nothing is searched.
  const Solution* known = album || fresh ? nullptr : solutionFor(container);
  auto tracks = scanWith(container, album, step, known);
  if (!album) addInnerGames(container, known, step, tracks);
  // (Too few of the songs it promises: another release is built differently, or someone's line is wrong.)
  // (The old games inside one often have nothing but short tunes.)
  const bool within = known && std::any_of(known->where.begin(), known->where.end(), [](const std::string& way) { return !innerWay(way).empty(); });
  if (known && std::count_if(tracks.begin(), tracks.end(), [&](const Track& t) { return t.music && (within || !t.jingle); }) * 2 < known->music) {
    if (scanStopped()) return tracks;
    tracks = scanWith(container, album, step, nullptr);
    addInnerGames(container, nullptr, step, tracks);
    known = nullptr;
  }
  // (What the database would say of it, with the games inside.)
  const bool inner = std::any_of(tracks.begin(), tracks.end(), [](const Track& t) { return t.file.find(kInnerGame) != std::string::npos; });
  if (!album && !known && (fresh || (inner && !hasMusicThere(container)))) {
    std::string engine;
    {
      std::lock_guard lock(container.noteLock);
      if (const auto word = container.notes.find("engine word"); word != container.notes.end()) engine = *static_cast<const std::string*>(word->second.get());
    }
    auto line = std::make_shared<std::string>(solutionLine(container, tracks, engine));
    std::lock_guard lock(container.noteLock);
    container.notes["solution line"] = line;
  }
  return tracks;
}

static std::vector<Track> scanWith(Container& container, bool album, const std::function<bool(int done, int total)>& step, const Solution* known) {
  struct Watch {
    // (A thread that did not call scanThread counts as a scanning one for as long as it is in here.)
    Watch() : was(tScan) {
      if (!was) scanThread(true);
      tLimit = Limit{};
      tLimit.on = true;
      tBanks = 0;
      tPieces.clear();
      tParts.clear(), tLoose.clear();
      allow(0);
    }
    ~Watch() {
      tLimit.on = false;
      if (!was) tScan = false;
    }
    bool was;
  } watch;
  libvgmstream_set_log(LIBVGMSTREAM_LOG_LEVEL_NONE, nullptr);
  libvgmstream_valid_t valid{};
  valid.accept_common = true;  // CD audio comes out as .wav, which vgmstream counts as common
  av_log_set_callback([](void*, int, const char*, va_list) {});
  std::vector<Track> tracks;
  const auto& files = container.files();
  const int total = int(files.size());
  // A flood of one kind of file: Shenmue II keeps 31,908 spoken lines on one disc, and opening every one took eight
  // minutes on a PC (far longer on a phone: the game that "held the scan up"). Music is long and lines are short, so of
  // a kind with thousands of files only the largest few hundred are opened.
  constexpr size_t kFlood = 3000, kKept = 400;
  std::map<std::string, int64_t> least;
  if (!album) {
    std::map<std::string, std::vector<int64_t>> sizes;
    for (const Entry& e : files) sizes[extensionOf(e.path)].push_back(e.size);
    for (auto& [kind, all] : sizes) {
      if (all.size() <= kFlood) continue;
      std::nth_element(all.begin(), all.begin() + (kKept - 1), all.end(), std::greater<int64_t>());
      least[kind] = all[kKept - 1];
    }
  }
  // A PlayStation 2 game with a list of its own that was worked out: nothing else is looked at.
  const bool ps2 = !album && container.find("SYSTEM.CNF") && container.image();
  const bool news = !known || known->kin;
  if (known && !followSolution(container, *known, tracks)) known = nullptr, tracks.clear();
  int64_t films = 0;
  std::vector<const Entry*> loose;
  std::string engine;
  // (Hitman 2 and Freedom Fighters have the same list on the GameCube.)
  const bool named = !known && (ps2 || (!album && container.find("&&systemdata/main.dol") && container.find("streams.wav"))) && ps2Named(container, tracks, &engine);
  if (ps2 && !named && !known) ps2Scores(container, tracks);
  else if (!named && !known && !album && container.find("&&systemdata/main.dol")) ps2Scores(container, tracks, true);  // (Square's on the GameCube)
  std::vector<std::pair<int64_t, int64_t>> instruments;
  if (!album && !named && !known && container.image() && psxDisc(container)) psxSongs(container, tracks, &instruments);
  // A CD-i disc: its files hold sound sectors whatever they are called (see xaIndex).
  const bool cdi = std::strcmp(container.format(), "CD-i") == 0;
  // A Saturn disc's songs for Sega's sound driver (its CD music and streams are found below as for any disc).
  if (!album && !known && !named) addSaturn(container, tracks);
  const bool gameCube = !album && container.find("&&systemdata/main.dol");
  const bool musyx = !album && (musyxSamples(container) || (container.find("&&systemdata/main.dol") && std::any_of(files.begin(), files.end(), [](const Entry& e) { return musyxAlone(e.path, extensionOf(e.path)); })) || (gameCube && !musyxNameless(container)->path.empty()) || (gameCube && std::any_of(files.begin(), files.end(), [&](const Entry& e) { return musyxLevelled(container, e); })));
  const bool dos = !album && isDos(container);
  std::set<std::string> dosRead;
  // (An Amiga CD that is known without such songs stays as it is known.)
  if (dos || (!album && !named && isAmigaCd(container) && (!known || std::find(known->where.begin(), known->where.end(), "dos") != known->where.end()))) addDos(container, tracks, dosRead);
  // (An Amiga game without a song among its files, and with music all the same: a small Amiga plays it.)
  if (!album && !known && !named && isAmiga(container) && std::none_of(tracks.begin(), tracks.end(), [](const Track& t) { return t.loops || double(t.samples) > 12.0 * t.sampleRate; }))
    if (const Entry* disks = container.find(kAmigaMachine)) chipTracks(container, *disks, tracks);
  for (int at = 0; at < total && !named; ++at) {
    const Entry& entry = files[size_t(at)];
    // Finding is the first nine tenths of the work, listening the rest.
    if (step && (at & 15) == 0 && !step(int(int64_t(at) * 900 / std::max(1, total)), 1000)) return {};
    if (gCancel.load() || scanStopped()) return {};
    const std::string kind = extensionOf(entry.path);
    // (Files whose names say music are opened all the same: Ocarina of Time on the Switch 2 keeps 349 BGM_ songs among
    // 26,000 sound files, and half of them were smaller than the 400th largest.)
    if (const auto flood = least.find(kind); flood != least.end() && entry.size < flood->second && hintOf(entry.path) != Hint::Music) continue;
    if (known && !solutionWants(*known, entry.path)) continue;
    if (dos && (dosRead.count(entry.path) || (kind != "wav" && kind != "ogg" && kind != "mp3" && kind != "flac" && kind != "aif" && kind != "aiff"))) continue;
    if (const char* as = album ? nullptr : saturnDisguise(container, entry); as && !(kind.size() == 1 && kind[0] >= '0' && kind[0] <= '9')) {
      // (Sankyo Fever's .ZZZ are AIFF.)
      char place[64];
      std::snprintf(place, sizeof place, "/@%012d-%lld.%s", 0, static_cast<long long>(entry.size), as);
      if (const Entry* other = container.find(entry.path + place)) {
        const size_t from = tracks.size();
        addStreams(container, *other, false, tracks);
        for (size_t i = from; i < tracks.size(); ++i) tracks[i].title = plainName(entry.path);
      }
      continue;
    }
    if (!album && (saturnStreams(container, entry, tracks) || segaCdStreams(container, entry, tracks))) continue;
    // (Its list comes first.)
    if (kind == "mus" && !album) {
      loose.push_back(&entry);
      continue;
    }
    // (Electronic Arts' films: every block of a gigabyte would be read to learn how long they are.)
    if (ps2 && kind == "mpc") continue;
    if (!album && movieFile(kind) && kind != "asf" && (films += entry.size) > (int64_t(100) << 20)) continue;
    allow(entry.size);
    if (kind == "sdat") {
      addSequences(container, entry, tracks);
    } else if (addItSongs(container, entry, tracks)) {
    } else if (addDseSongs(container, entry, tracks)) {
    } else if (addRowSet(container, entry, tracks)) {
    } else if (addLsRows(container, entry, tracks)) {
    } else if (addRowSong(container, entry, tracks)) {
    } else if (nwArchiveFile(kind)) {
      addNwSequences(container, entry, tracks);
    } else if (jaiSetup(entry)) {
      addJaiSequences(container, entry, tracks);
    } else if (musyx && addMusyxSongs(container, entry, tracks)) {
    } else if (gameCube && synFile(kind) && addSynSongs(container, entry, tracks)) {
    } else if (kind == "gba") {
      addSongs(container, entry, tracks);
      // (Few or none: the game may mix its music itself. Then it has to play it.)
      if (!known && tracks.size() < 3) {
        std::vector<Track> own;
        chipTracks(container, entry, own);
        if (std::count_if(own.begin(), own.end(), [](const Track& t) { return t.music && !t.jingle; }) > int64_t(tracks.size())) tracks = std::move(own);
      }
    } else if (kind == "n64" && (entry.path == "rom.n64" || entry.path == "&&systemdata/audiorom.n64")) {
      addCartridge(container, entry, tracks);
    } else if (!known && entry.path.rfind("rom.on.", 0) != 0 && (entry.path == "rom.gb" || entry.path == "rom.nes" || entry.path == "rom.fds" || entry.path == "rom.sfc" || entry.path == "rom.sms" || entry.path == "rom.gg" || entry.path == "rom.pce" || entry.path == "rom.sgx" || entry.path == "rom.msx" || entry.path == "rom.col" || entry.path == "rom.sg" || entry.path == "rom.md" || entry.path == "rom.32x" || entry.path == "rom.vb" || entry.path == "rom.ws" || entry.path == "rom.ngp" || homeMachine(entry.path) || boardFile(entry.path))) {
      chipTracks(container, entry, tracks);
    } else if (arduProgram(entry.path)) {
      addArduboy(container, entry, tracks);
    } else if (picoCart(entry.path)) {
      addPico(container, entry, tracks);
    } else if (album && packFile(entry.path)) {
      addPack(container, entry, tracks);
    } else if (!album && nxRulesFile(entry.path)) {
      addNxSongs(container, entry, tracks);
    } else if (!album && ps2 && (kind == "sco" || kind == "scp") && stocSongs(container, entry, tracks)) {
    } else if (!album && ps2 && (kind == "imf" || kind == "isf") && heroSongs(container, entry, tracks)) {
    } else if (!album && ps2 && kind == "msv" && slowedSong(entry)) {
      // (Guitar Hero's practice: a song's guitar alone, slowed down three times.)
      const size_t from = tracks.size();
      addStreams(container, entry, false, tracks);
      for (size_t i = from; i < tracks.size(); ++i) tracks[i].about = "sounds/practice";
    } else if (!album && gameCubeStreams(container, entry, tracks)) {
    } else if (!album && msbFile(entry.path) && addNotes(container, entry, msbSongs(container, entry), tracks)) {
    } else if (!album && isDreamcast(container) && dtpkFile(container, entry) && addNotes(container, entry, dtpkSongs(container, entry), tracks) && kind != "afs") {
    } else if (!album && isDreamcast(container) && crystalFile(container, entry, tracks)) {
    } else if (!album && dreamcastStreams(container, entry, tracks)) {
    } else if (ps2 && (kind == "bin" || (kind.size() == 3 && kind[1] == 'n' && kind[2] == 's')) && koeiStreams(container, entry, tracks)) {
    } else if (!album && kind.size() == 1 && kind[0] >= '0' && kind[0] <= '9' && entry.size >= 0x800 && aiffInside(container, entry)) {
      // (Sexy Parodius on the Saturn: plain AIFF songs named BOSS_ST1.1, BOSS_ST1.2.)
      char place[64];
      std::snprintf(place, sizeof place, "/@%012d-%lld.aiff", 0, static_cast<long long>(entry.size));
      if (const Entry* as = container.find(entry.path + place)) {
        const size_t from = tracks.size();
        addStreams(container, *as, false, tracks);
        for (size_t i = from; i < tracks.size(); ++i) tracks[i].title = plainName(entry.path) + " " + kind;
      }
    } else if (!album && kind == "bytes" && entry.size >= 0x800 && libvgmstream_is_valid(entry.path.substr(0, entry.path.size() - 6).c_str(), &valid)) {
      // (Unity keeps a sound file as a "TextAsset", its own name with .bytes behind: Kingdom Hearts Melody of Memory's
      // MUSIC0000139.nx.sab.bytes. The same bytes, under the name they had.)
      char place[64];
      std::snprintf(place, sizeof place, "/@%012d-%lld.%s", 0, static_cast<long long>(entry.size), extensionOf(entry.path.substr(0, entry.path.size() - 6)).c_str());
      if (const Entry* as = container.find(entry.path + place)) addStreams(container, *as, false, tracks);
    // (Small files are skipped, but not a header whose sound is in a file beside it: one song's .spt is 78 bytes.)
    } else if (eaList(entry.path) || (kind != "raw" && (entry.size >= 0x800 || ((kind == "spt" || kind == "ish") && entry.size >= 0x20)) && (libvgmstream_is_valid(entry.path.c_str(), &valid) || kind == "fda" || cdi))) {
      addStreams(container, entry, album && musicFile(entry.path), tracks);
    }
  }
  // (A Commodore 64 game that gave no song: once more with nobody touching anything, see commodore.cpp.)
  if (!album && !known && !named)
    for (const char* second : {"rom.on.d64", "rom.on.tap", "rom.on.crt"})
      if (const Entry* onward = container.find(second); onward && std::none_of(tracks.begin(), tracks.end(), [](const Track& t) { return t.music && (t.loops || double(t.samples) > 12.0 * t.sampleRate); })) chipTracks(container, *onward, tracks);

  for (const Entry* entry : loose) {
    if (gCancel.load() || scanStopped()) return {};
    if (tPieces.count(lowerCase(entry->path))) continue;
    allow(entry->size);
    addStreams(container, *entry, false, tracks);
  }

  if (known) {
    for (const std::string& way : known->where) {
      if (way.rfind("carved ", 0) != 0) continue;
      std::vector<std::string> names = solutionFiles(way);
      int number = 0;
      for (const std::string& name : names) {
        const Entry* found = container.find(name);
        if (gCancel.load() || scanStopped()) return {};
        if (!found) continue;
        allow(found->size);
        const size_t from = tracks.size();
        ++number;
        const std::string outer = name.substr(0, madeUp(name));
        addCarved(container, *found, plainName(outer) + " " + std::to_string(number), tracks);
        // (A Saturn file that is a stream under another ending has the name it got above, without a number: names are judged too.)
        const Entry* file = name.find("/@000000000000-") != std::string::npos ? container.find(outer) : nullptr;
        const bool whole = file && saturnDisguise(container, *file);
        for (size_t i = from; i < tracks.size(); ++i) {
          if (whole || tracks[i].title.empty() || tracks[i].title[0] == '@') tracks[i].title = plainName(outer) + (whole ? "" : " " + std::to_string(number));
        }
      }
    }
  }

  // Hardly any music: it may lie inside the big data files.
  int plenty = 0, odd = 0;
  for (const Track& t : tracks) {
    if ((t.play > 0 ? t.play : playSeconds(t)) < 40 || filmTrack(t)) continue;
    // (Streams under names of their own, disc.cpp: a few of them don't say that the rest isn't in the big files. Suikoden.)
    if (const size_t slash = t.file.rfind('/'); (hasSuffix(t.file, ".xa") || hasSuffix(t.file, ".str")) && slash != std::string::npos && container.find(t.file.substr(0, slash))) { ++odd; continue; }
    if (psxNotes(t.file)) continue;  // (a PlayStation game may have both, notes and streams)
    if (t.file.find(".gob/") != std::string::npos) continue;  // (nds_packs.cpp; there can be Ogg songs beside those. Guitar Hero: On Tour.)
    // (Long lines of talk in one channel are not it: The Fast and the Furious, Pitfall.)
    const Hint hint = ps2 ? hintOf(t.file) : Hint::None;
    plenty += !ps2 || hint == Hint::Music || (hint == Hint::None && t.channels >= 2);
  }
  if (odd >= 15) plenty += odd;
  // (A few songs, and big files nobody looked into: those may be a demo's.)
  if (!album && !named && !known && ps2 && plenty >= 3 && plenty < 10) {
    std::set<std::string> seen;
    for (const Entry& e : files) {
      for (size_t at = e.path.find('/'); at != std::string::npos; at = e.path.find('/', at + 1)) seen.insert(e.path.substr(0, at));
    }
    for (const Track& t : tracks) seen.insert(t.file);
    int64_t unread = 0;
    for (const Entry& e : files) {
      if (e.size > (int64_t(64) << 20) && !seen.count(e.path) && !movieFile(extensionOf(e.path)) && extensionOf(e.path) != "mpc") unread += e.size;
    }
    if (unread > (int64_t(600) << 20)) plenty = 0;
  }
  if (ps2 && searchingDeeply()) plenty = 0;
  if (!album && !named && !known && plenty < 3) {
    constexpr int64_t kLeast = 512 << 10, kMost = int64_t(6) << 30;
    std::set<std::string> known;
    for (const Track& t : tracks) known.insert(t.file);
    int64_t whole = 1, sofar = 0;
    std::vector<const Entry*> big;
    std::set<std::string> games;  // (a game inside this one is read by its own player)
    for (const std::string& path : innerGames(container)) games.insert(path.substr(0, path.find(kInnerGame)));
    for (const Entry& e : files) {
      if (games.count(e.path) && e.path != "&&systemdata/main.dol") continue;
      if (e.size < kLeast || known.count(e.path) || movieFile(extensionOf(e.path)) || extensionOf(e.path) == "gba" || extensionOf(e.path) == "n64" || extensionOf(e.path) == "gb" || extensionOf(e.path) == "nes" || extensionOf(e.path) == "sfc" || extensionOf(e.path) == "sms" || extensionOf(e.path) == "gg" || extensionOf(e.path) == "sg" || extensionOf(e.path) == "md" || whole > kMost) continue;
      // An archive whose list was read is done, and so are copies of it that only fill the disc (Ice Age 3: "PAD.000").
      const auto listed = [&](const Entry& e) { return extensionOf(e.path) != "gob" && std::any_of(files.begin(), files.end(), [&](const Entry& in) { return in.path.size() > e.path.size() && in.path[e.path.size()] == '/' && in.path.compare(0, e.path.size(), e.path) == 0 && in.path.find(".MIX.") == std::string::npos; }); };
      if (listed(e)) continue;
      if (ps2 && e.size > (16 << 20) && std::any_of(files.begin(), files.end(), [&](const Entry& o) {
        if (&o == &e || o.size != e.size || !listed(o)) return false;
        const auto one = container.open(o), two = container.open(e);
        std::vector<uint8_t> a(0x4000), b(0x4000);
        for (int k = 0; k < 8; ++k) {
          const int64_t at = (e.size - 0x4000) / 8 * k;
          if (!one || !two || !one->read(at, a.data(), a.size()) || !two->read(at, b.data(), b.size()) || a != b) return false;
        }
        return true;
      })) continue;
      big.push_back(&e);
      int64_t from = 0, to = e.size;
      whole += arcStreamRange(container, e, from, to) ? to - from : e.size;
    }
    // A PlayStation 2 disc can hide most of itself: what no file covers is looked through as well.
    struct Part {
      std::string path;
      int64_t from, to;
    };
    std::vector<Part> parts;
    for (const Entry* e : big) {
      int64_t from = 0, to = e->size;
      arcStreamRange(container, *e, from, to);  // (only where Super Smash Bros. Ultimate keeps its songs)
      parts.push_back({e->path, from, to});
    }
    if (ps2) {
      std::vector<std::pair<int64_t, int64_t>> taken;
      for (const Entry& e : files) if (!insideFile(container, e.path)) taken.push_back({e.offset, e.offset + e.size});
      std::sort(taken.begin(), taken.end());
      const int64_t end = container.find(kWholeDisc) ? container.find(kWholeDisc)->size : 0;
      int64_t at = 600 * 2048;
      taken.push_back({end, end});
      for (const auto& [from, to] : taken) {
        if (from - at > (4 << 20) && whole < kMost) parts.push_back({kWholeDisc, (at + 2047) / 2048 * 2048, from}), whole += from - at;
        at = std::max(at, to);
      }
    }
    if (std::getenv("QUICKLIST")) parts.clear();  // (for studies with the PC tool: only what has a name)
    std::vector<PsFound> unnamed;
    NoteFinder notes;
    for (const Part& part : parts) {
      const Entry* e = container.find(part.path);
      if (!e) continue;
      bool stopped = false;
      PsFinder raw(256 << 10);
      const auto names = carve(container, *e, [&](int64_t bytes) {
        stopped = step && !step(int(850 * (double(sofar + bytes) / double(whole))), 1000);
        return !stopped;
      }, ps2 ? &raw : nullptr, part.from, part.to, ps2 ? &notes : nullptr);
      if (stopped) return {};
      sofar += part.to - part.from;
      const std::string called = plainName(part.path);
      int number = 0;
      std::vector<std::pair<int64_t, int64_t>> known;
      for (const std::string& line : names) {
        // (Behind a tab: what the game calls it.)
        const size_t tab = line.find('\t');
        const std::string name = line.substr(0, tab), about = tab == std::string::npos ? "" : line.substr(tab + 1);
        const Entry* found = container.find(name);
        const size_t from = tracks.size();
        if (gCancel.load() || scanStopped()) return {};
        if (found) allow(found->size);
        if (found && packFile(name) == false) addCarved(container, *found, called + " " + std::to_string(number + 1), tracks);
        if (found && tracks.size() > from) known.push_back({found->offset, found->offset + found->size});
        ++number;
        for (size_t i = from; i < tracks.size(); ++i) {
          if (tracks[i].title.empty() || tracks[i].title[0] == '@') tracks[i].title = called + " " + std::to_string(number);
          if (!about.empty()) tracks[i].about = about, tracks[i].title = titled(about + ".");
        }
      }
      for (const PsStretch& s : raw.found) {
        if (std::none_of(known.begin(), known.end(), [&](const auto& k) { return s.start < k.second && k.first < s.end; })) unnamed.push_back({part.path, s, {}});
      }
    }
    if (ps2) {
      // (An instrument bank is full of short sounds: none of them is a song.)
      notes.tracks(container, tracks);
      std::erase_if(unnamed, [&](const PsFound& f) { return notes.covers(f.file, f.at.start, f.at.end); });
    }
    if (!instruments.empty()) {
      std::erase_if(unnamed, [&](const PsFound& f) {
        const Entry* e = container.find(f.file);
        const int64_t at = e ? e->offset + f.at.start : 0, end = e ? e->offset + f.at.end : 0;
        return std::any_of(instruments.begin(), instruments.end(), [&](const auto& i) { return std::min(end, i.second) - std::max(at, i.first) > (end - at) / 2; });
      });
    }
    if (ps2) koeiLying(container, unnamed, tracks);
    if (!unnamed.empty()) {
      // The longest of a great many: the rest is talk.
      constexpr size_t kMany = 600;
      if (unnamed.size() > kMany) {
        std::nth_element(unnamed.begin(), unnamed.begin() + kMany, unnamed.end(), [](const PsFound& a, const PsFound& b) { return a.at.end - a.at.start > b.at.end - b.at.start; });
        unnamed.resize(kMany);
        std::sort(unnamed.begin(), unnamed.end(), [](const PsFound& a, const PsFound& b) { return a.file != b.file ? a.file < b.file : a.at.start < b.at.start; });
      }
      bool stopped = false;
      psShape(container, unnamed, [&](double done) {
        stopped = scanStopped() || (step && !step(850 + int(50 * done), 1000));
        return !stopped;
      });
      if (stopped) return {};
      std::map<std::string, int> numbers;
      for (const PsFound& f : unnamed) {
        if (f.sound.channels < 1 || f.sound.size <= 0) continue;
        const std::string called = plainName(f.file);
        tracks.push_back(rawTrack(f.file, f.sound, called + " " + std::to_string(++numbers[called])));
      }
    }
  }

  const auto longOnes = [&] { return std::count_if(tracks.begin(), tracks.end(), [](const Track& t) { return playSeconds(t) >= 40; }); };
  // GameCube and Wii: Nintendo's own heads inside files nobody could read.
  if (!album && !named && !known && container.find("&&systemdata/main.dol") && std::count_if(tracks.begin(), tracks.end(), [](const Track& t) {
        const std::string path = "/" + lowerCase(t.file);
        return playSeconds(t) >= 40 && !filmTrack(t) && extensionOf(t.file) != "h4m" && path.find("movie/") == std::string::npos && path.find("movies/") == std::string::npos && path.find("video/") == std::string::npos && path.find("/fmv") == std::string::npos;
      }) < 3) {
    std::set<std::string> have;
    for (const Track& t : tracks) if (playSeconds(t) >= 10) have.insert(t.file.substr(0, t.file.rfind("/@")));
    const std::vector<Entry> all(files.begin(), files.end());
    int64_t whole = 1, sofar = 0;
    std::vector<const Entry*> unread;
    for (const Entry& e : all) {
      if (e.size < (512 << 10) || have.count(e.path) || movieFile(extensionOf(e.path))) continue;
      unread.push_back(&e), whole += e.size;
    }
    for (const Entry* e : unread) {
      if (gCancel.load() || scanStopped()) return {};
      bool stopped = false;
      dspInside(container, *e, plainName(e->path), tracks, [&](int64_t bytes) {
        stopped = step && !step(850 + int(100 * (double(sofar + bytes) / double(whole))), 1000);
        return !stopped;
      });
      if (stopped) return {};
      sofar += e->size;
    }
  }

  // The Dreamcast's plain recordings, after everything that says itself what it is has been looked for.
  if (!album && !named && !known && plenty < 3 && isDreamcast(container) && longOnes() < 3) {
    // (What the first look took as one sound of a quarter of an hour or more is looked at again: it may be many songs.)
    tracks.erase(std::remove_if(tracks.begin(), tracks.end(), [](const Track& t) { return hasSuffix(t.file, "g.genh") && t.sampleRate > 0 && double(t.samples) / t.sampleRate >= 900; }), tracks.end());
    std::set<std::string> have;
    for (const Track& t : tracks) have.insert(t.file.substr(0, t.file.rfind("/@")));
    for (const Entry& e : files) {
      if (gCancel.load() || scanStopped()) return {};
      if (!have.count(e.path)) dreamcastPlain(container, e, tracks);
    }
  }

  // How many files share a folder and kind.
  std::map<std::string, int> alike;
  const auto mapped = std::count_if(tracks.begin(), tracks.end(), [](const Track& t) { return t.file.find(".mpf/@song~c") != std::string::npos; });
  for (Track& t : tracks) {
    if (t.play <= 0) t.play = playSeconds(t);
    ++alike[folderOf(t.file) + "|" + extensionOf(t.file)];
  }

  // A set played by a copy of the whole console (Nintendo 64, PlayStation) costs real work to hear, and this is what made
  // phones hot: forty songs a game, twelve seconds each. Four of its songs are heard and the set shares the lowest of
  // their levels: it was written for one sound chip, so one level fits all of it, and the songs keep their loudness
  // next to each other. A set of which those four say nothing is heard song by song as before.
  std::map<std::string, float> setGain;
  {
    std::map<std::string, std::vector<const Track*>> sets;
    for (const Track& t : tracks)
      if (t.play >= 12 && t.sampleRate >= 4000 && (album ? packCostly(t.file) : t.music && chipSongPath(t.file))) sets[folderOf(t.file) + "|" + extensionOf(t.file)].push_back(&t);
    for (const auto& [key, songs] : sets) {
      if (songs.size() < 6) continue;
      float lowest = 0;
      int heardSongs = 0;
      for (size_t i = 0; i < 4; ++i) {
        if (gCancel.load() || scanStopped()) return {};
        if (step && !step(900, 1000)) return {};
        allow(15 << 20);
        const Heard heard = listen(container, *songs[(2 * i + 1) * songs.size() / 8], 12);
        if (heard.silent) continue;
        lowest = heardSongs++ ? std::min(lowest, heard.gain) : heard.gain;
      }
      // (A decibel of room: a song that was not heard may be a little louder than the four that were.)
      if (heardSongs >= 3) setGain[key] = lowest * 0.89f;
    }
  }

  if (!album) joinNeighbours(tracks), joinHalves(container, tracks), oneLanguage(tracks);
  if (!album) unityNames(container, tracks);
  std::vector<Track> music, sounds, tunes;
  int looks = 0;  // recordings looked at for a tune
  std::set<std::string> seen;
  // Levels that each bring their own copy of a song: as long to the sample, as loud and as tuneful to four places.
  std::map<std::string, std::string> heardIn;
  auto fileOf = [](const Track& t) { return t.file.substr(0, madeUp(t.file, true)); };
  auto heardBefore = [&](const Track& t) {
    char shape[128];
    std::snprintf(shape, sizeof shape, "=%lld|%lld|%lld|%d|%.4f|%.4f", static_cast<long long>(t.samples), static_cast<long long>(t.loopStart), static_cast<long long>(t.loopEnd), t.sampleRate, double(t.gain), double(t.tone));
    if (seen.insert(shape).second) {
      heardIn[shape] = fileOf(t);
      return false;
    }
    return t.file.find("~nine~") == std::string::npos || heardIn[shape] != fileOf(t);  // (two versions may begin alike)
  };
  std::map<std::string, uint64_t> prints;
  // A song kept as two files, one a channel, comes out once in stereo from either half; the half that stayed alone
  // (in one channel, just as long) is left out (NFL Blitz, RedCard, Hunter: The Reckoning).
  std::set<std::string> halves;
  {
    std::map<std::string, const Track*> byFile;
    for (const Track& t : tracks) byFile.emplace(t.file, &t);
    for (const Track& t : tracks) {
      if (t.channels != 1) continue;
      const std::string other = otherSide(t.file);
      const auto found = other.empty() ? byFile.end() : byFile.find(other);
      if (found != byFile.end() && found->second->channels == 2 && found->second->samples == t.samples) halves.insert(t.file);
    }
  }
  // Raven's engine, X-Men Legends and Marvel: Ultimate Alliance: all sound lies in a folder "sounds". A level's "_c" is its fight's music, "_a" its noise. Where there is only a
  // "_v", both lie among hundreds of spoken lines: long, in stereo, their names kept as numbers that add the last letter up, so the noise is two below its song.
  std::map<std::string, int> ravens;  // file, '#' and number -> 1 song, -1 noise
  if (!album) {
    std::map<std::string, std::set<int>> banks;
    for (const Track& t : tracks) {
      const std::string bank = lowerCase(t.file);
      if (t.channels < 2 || t.play < 30 || (!hasSuffix(bank, ".zss") && !hasSuffix(bank, ".ens")) || bank.find("sounds/") == std::string::npos) continue;
      const std::string name = bank.substr(0, bank.size() - 4);
      const std::string key = t.file + "#" + std::to_string(t.subsong);
      ravens[key] = hasSuffix(name, "_a") ? -1 : hasSuffix(name, "_c") ? 1 : 0;
      if (!ravens[key]) banks[t.file].insert(std::max(1, t.subsong));
    }
    for (const auto& [file, subs] : banks) {
      const Entry* entry = container.find(file);
      const auto source = entry ? container.open(*entry) : nullptr;
      uint8_t h[0x1C];
      if (!source || !source->read(0, h, sizeof h) || std::memcmp(h, "ZSND", 4) != 0) continue;
      const bool high = std::memcmp(h + 4, "GCUB", 4) == 0 || std::memcmp(h + 4, "XENO", 4) == 0;
      auto word = [&](const uint8_t* p) { return high ? uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3] : uint32_t(p[3]) << 24 | uint32_t(p[2]) << 16 | uint32_t(p[1]) << 8 | p[0]; };
      const uint32_t count = word(h + 0x10), names = word(h + 0x14), cues = word(h + 0x18);
      if (!count || count > 20000 || cues != names + count * 8) continue;
      std::vector<uint8_t> list(size_t(count) * 32);
      if (!source->read(names, list.data(), list.size())) continue;
      std::map<uint32_t, int> long_;  // a name's number -> which long sound in stereo
      for (uint32_t i = 0; i < count; ++i) {
        const uint32_t cue = word(&list[i * 8 + 4]);
        if (cue >= count) continue;
        const uint8_t* p = &list[size_t(count) * 8 + cue * 24];
        const int sound = (high ? p[0] << 8 | p[1] : p[1] << 8 | p[0]) + 1;
        if (subs.count(sound)) long_[word(&list[i * 8])] = sound;
      }
      for (const auto& [name, sound] : long_) ravens[file + "#" + std::to_string(sound)] = long_.count(name + 2) ? -1 : 1;
    }
  }
  int done = 0;
  // LEFTOUT=1 (the PC tool): what was found and is not listed.
  std::vector<Track> found;
  if (std::getenv("LEFTOUT")) found = tracks;
  for (Track& t : tracks) {
    if (step && !step(900 + int(int64_t(done) * 100 / int64_t(tracks.size())), 1000)) return {};
    if (gCancel.load() || scanStopped()) return {};
    // Listening to one track's opening: a minute at the very most.
    allow(15 << 20);
    ++done;
    if (t.play < 0.5 || t.sampleRate < 4000 || halves.count(t.file)) continue;
    // The same stream kept twice (once a language, once a stage) is listed once.
    char shape[128];
    std::snprintf(shape, sizeof shape, "%llx|%lld|%lld|%d|%d", static_cast<unsigned long long>(album ? 0 : printOf(container, t.file, prints)), static_cast<long long>(t.samples), static_cast<long long>(t.loopStart), t.sampleRate, t.subsong);
    // (The versions of one song are already known to be different.)
    const bool version = t.file.find("~nine~") != std::string::npos || t.file.find("/@score~notes~n") != std::string::npos || t.file.find("/@score~notes~a") != std::string::npos || psxNotes(t.file);
    if (!album && !version && !chipSongPath(t.file) && !picoCart(t.file) && !arduProgram(t.file) && !seen.insert(shape).second) continue;
    if (!album && t.subsong && t.play >= 20) {
      // Every level's bank may name the same song out of one big file: the same name and, to the sample, the same length.
      std::snprintf(shape, sizeof shape, "|%lld|%lld|%lld|%d|", static_cast<long long>(t.samples), static_cast<long long>(t.loopStart), static_cast<long long>(t.loopEnd), t.sampleRate);
      if (!seen.insert(t.title + shape).second) continue;
    }
    if (album) {
      // A pack or album was put together by hand: only its short stings are sounds.
      // (In a file that is the whole game the loops were worked out from the notes, and an overworld's song may be short.)
      const bool whole = t.codec == "nsf" || t.codec == "nsfe" || t.codec == "gbs";
      t.music = t.play >= 25 || ((!t.loops || whole) && t.play >= 12);
      const auto shared = packCostly(t.file) ? setGain.find(folderOf(t.file) + "|" + extensionOf(t.file)) : setGain.end();
      if (shared != setGain.end() && t.play >= 12) {
        t.gain = shared->second;
      } else {
        const Heard heard = listen(container, t, 12);
        if (heard.silent) continue;
        t.gain = heard.gain;
      }
    } else if (chipSongPath(t.file) || picoCart(t.file) || arduProgram(t.file)) {
      // (Music or not was told from its notes; one sound chip, so one level fits all.)
      const auto shared = setGain.find(folderOf(t.file) + "|" + extensionOf(t.file));
      if (t.music && shared != setGain.end()) {
        t.gain = shared->second;
      } else if (t.music) {
        const Heard heard = listen(container, t, 12);
        if (heard.silent) continue;
        t.gain = heard.gain;
      }
    } else {
      // ("Song 12" is what this reader calls a file that says nothing.)
      const bool written = t.codec.find("sequence") != std::string::npos;  // notes: no need to ask whether it is wind
      // (A sequence's archive holds everything, whatever it is called: its own name counts.)
      // (Call of Duty: Finest Hour keeps its score among the stereo streams of a folder called after the language: heard, not read.)
      const bool stereo = t.channels == 2 && lowerCase(t.file).find("/ngc_") != std::string::npos && hasSuffix(lowerCase(t.file), "s1.rws");
      const auto raven = ravens.empty() ? ravens.end() : ravens.find(t.file + "#" + std::to_string(t.subsong));
      const Hint named = raven != ravens.end() ? raven->second > 0 ? Hint::Music : raven->second < 0 ? Hint::Sound : Hint::None : stereo ? Hint::None : hintOf(!t.about.empty() ? t.about : t.codec == "DS sequence" || t.codec == "3DS sequence" || t.codec == "Wii U sequence" || t.codec == "Wii sequence" ? t.title : !written && t.title.rfind("Song ", 0) == 0 ? t.file : t.file + "/" + t.title);
      // (Spyro 2's songs lie among its speeches, in SPEECH.STR: long, in stereo and at the full rate, which nobody's lines are.)
      const Hint hint = named == Hint::Sound && t.channels == 2 && t.sampleRate == 37800 && t.play >= 150 && t.codec.rfind("CD-ROM XA", 0) == 0 ? Hint::None : named;
      t.music = scoreOf(t, hint, alike[folderOf(t.file) + "|" + extensionOf(t.file)]) >= 2 && t.play >= 20 && !filmTrack(t);
      if (t.about == "music/film") t.music = true;  // (heard from end to end when it was found)
      // (Hundreds of EA's pieces in a row with no list to say what belongs together.)
      if (t.play > 3600 && hasSuffix(t.file, ".eapieces")) t.music = false;
      if (tParts.count(t.file)) t.music = false;
      // (Where a map gives all songs of a game, its banks' long sounds are crowds.)
      if (mapped >= 8 && (hasSuffix(t.file, ".abk") || t.file.find(".ast/") != std::string::npos)) t.music = false;
      // (More than half an hour of samples in one go: a commentator's lines. VR Soccer.)
      if (t.play > 1800 && hint != Hint::Music && t.channels <= 2 && hasSuffix(t.file, "g.genh")) t.music = false;
      if (t.music) {
        const Heard heard = listen(container, t, t.codec == "Dreamcast sequence" ? 12 : 30);
        if (heard.silent) continue;
        t.gain = heard.gain, t.tone = float(heard.tone);
        if (heardBefore(t)) continue;
        // Talk: many gaps, the same in both ears, and it does not come round again.
        // (Suchie-Pai Adventure marks each of its lines as going round, from end to end.)
        const bool round = t.loops && !(t.channels == 1 && t.loopStart * 20 <= t.sampleRate && (t.samples - t.loopEnd) * 20 <= t.sampleRate);
        // ("Song" is what a nameless one is called here: no sign of music.)
        if ((hint != Hint::Music || (t.title == "Song" && hintOf(t.file) != Hint::Music)) && !round && heard.pauses > (t.loops ? alike[folderOf(t.file) + "|" + extensionOf(t.file)] > 60 ? 0.05 : 0.1 : 0.2) && heard.sides < 0.05) t.music = false;
        // Wind, rain, an engine: long loops like music's, without a single note.
        // (The scenes of Skies of Arcadia Legends keep their wind, engines and footsteps as notes too; its songs are all below -1.2.)
        if (t.tone > -1.2 && t.codec == "MusyX sequence" && hasSuffix(t.file, ".info")) t.music = false;
        // (Eurocom's nameless ones: engines, wind and machines go round for minutes as its songs do, without a beat or a note.)
        if (hint == Hint::None && hasSuffix(t.file, ".sfx") && t.file.find(".000/") != std::string::npos && 
            ((t.channels <= 2 && t.tone > -0.95 && heard.strike < 5.5) || (t.channels <= 2 && t.tone > -0.72 && heard.strike < 7) || (!t.loops && t.tone > -1.2 && heard.pauses > 0.1))) t.music = false;
        if (t.tone > kNoise && (t.file.find("/@score~notes~") != std::string::npos || (hint != Hint::Music && !written))) t.music = false;
      } else if (lowerCase(t.title).find("dummy") != std::string::npos || lowerCase(t.title).find("silen") != std::string::npos) {
        continue;
      }
    }
    // (A Dreamcast's sequence of one key or three was told from its notes to be an effect.)
    if (!t.music && t.play >= 2 && t.play < 45 && !tParts.count(t.file) && !tLoose.count(t.file) && t.about != "sfx/sequence") {
      const bool chip = album || chipSongPath(t.file), written = chip || t.codec.find("sequence") != std::string::npos;
      const Hint hint = chip ? Hint::None : hintOf(!t.about.empty() ? t.about : written ? t.title : t.file);
      bool tune = false;
      if (t.about == "music/once") {
        tune = t.play >= 3;
      } else if (album && packCostly(t.file)) {
        tune = t.play >= 3;  // (a set made by hand, and dear to listen to: its short ones are its jingles)
      } else if (written || (hint != Hint::Sound && !filmTrack(t) && !movieFile(extensionOf(t.file)) && !talky(t.file) &&
                 (hint == Hint::Music || ((t.channels >= 2 || alike[folderOf(t.file) + "|" + extensionOf(t.file)] <= 400) && ++looks <= 400)))) {
        allow(15 << 20);
        countNotes(container, t);
        tune = isTune(t, written, hint == Hint::Music);
      }
      if (tune) {
        const Heard heard = listen(container, t, 12);
        if (!heard.silent) {
          t.music = t.jingle = true, t.gain = heard.gain, t.tone = float(heard.tone);
          if (album) music.push_back(std::move(t));
          else if (!heardBefore(t)) tunes.push_back(std::move(t));
          continue;
        }
      }
    }
    (t.music ? music : sounds).push_back(std::move(t));
  }
  for (const Track& f : found) {
    const auto same = [&](const Track& t) { return t.subsong == f.subsong && t.file == f.file; };
    if (std::none_of(music.begin(), music.end(), same) && std::none_of(sounds.begin(), sounds.end(), same) && std::none_of(tunes.begin(), tunes.end(), same)) {
      const Heard heard = f.play >= 0.5 && !scanStopped() ? listen(container, f, 30) : Heard{};
      std::fprintf(stderr, "LEFTOUT\t%s#%d\t%.1f s\t%s\tgain %.4f tone %.4f\tloop %lld-%lld\n", f.file.c_str(), f.subsong, f.play, heard.silent ? "silent" : "sounds", heard.gain, heard.tone, (long long)f.loopStart, (long long)f.loopEnd);
    }
  }
  if (!album) xaPlaces(container, music, sounds);
  // A game whose music has one channel: what was found without a name, is long and has no gaps is taken for it. And one
  // that keeps its music among the sounds of its places ("amb_fx"): what is long, in stereo and has notes.
  // (Max Payne: six songs in stereo, and the rest as separate sides of unequal length.)
  const size_t lone = size_t(std::count_if(sounds.begin(), sounds.end(), [](const Track& t) { return t.channels == 1 && t.play >= 60 && madeUp(t.file, true) != std::string::npos; }));
  // (What a film plays, found under a name of its own, is no sign that the songs were found: Um Jammer Lammy.)
  const auto filmed = [&](const Track& t) { const size_t slash = t.file.rfind('/'); return hasSuffix(t.file, ".str") && slash != std::string::npos && container.find(t.file.substr(0, slash)); };
  const bool few = std::count_if(music.begin(), music.end(), [&](const Track& t) { return !filmed(t) && t.file.find(".gob/") == std::string::npos; }) < 3;
  // (A handheld with two small speakers keeps its songs in one channel, and short ones. Some games keep long songs in one
  // channel among numbered sounds: True Crime's licensed songs are Sounds/072.dsp and on, four minutes each.)
  const bool small = std::strcmp(container.format(), "Nintendo DS") == 0;
  // (Vicious Engine games keep everything in Sounds/, their songs as stereo .str: see BareDsp.)
  bool bare = false;
  {
    std::lock_guard lock(container.noteLock);
    bare = container.notes.count("bare dsp rate str") > 0;
  }
  const bool scarce = !album && (few || bare || (music.size() < 12 && lone >= 2 * music.size()));
  // (A second time, less strictly, for a DS game that has no song at all after the first.)
  for (int none = 0; none < (small ? 2 : 1); ++none) {
    if (!scarce || (none && !music.empty())) break;
    int heardSounds = 0;
    for (size_t i = 0; i < sounds.size();) {
      Track& t = sounds[i];
      // (Their songs are loops of 20 seconds and more: Madagascar 3's are 26 to 30.)
      const bool bareSong = bare && t.channels >= 2 && hasSuffix(t.file, ".str");
      const bool raw = (hasSuffix(t.file, "g.genh") || (madeUp(t.file, true) != std::string::npos && madeUp(t.file, true) != t.file.rfind(kBothSides) && !hasSuffix(t.file, ".bik") && !filmTrack(t))) && hintOf(t.file) != Hint::Sound, among = (few || bareSong) && !raw && (t.channels >= 2 || small || t.play >= 90) && !filmTrack(t) && !talky(t.file) && ++heardSounds < 600;
      // (A film's sound was heard from end to end when it was found.)
      if (t.play < (none && among ? (hintOf(t.file) == Hint::Music ? 6.5 : 20) : small && among ? 24 : bareSong ? 20 : 45) || (raw && t.play > 1800) || !(raw || among) || t.about == "speech/film") {
        ++i;
        continue;
      }
      if (step && !step(995, 1000)) return {};
      allow(15 << 20);
      const Heard heard = listen(container, t, 30);
      const bool called = none && among && hintOf(t.file) == Hint::Music;  // (its name says it)
      if (heard.silent || (!called && (heard.pauses > (raw ? 0.08 : 0.3) || heard.tone > (raw ? kNoise : -0.72)))) {
        ++i;
        continue;
      }
      t.music = true, t.gain = heard.gain, t.tone = float(heard.tone);
      if (!heardBefore(t)) music.push_back(std::move(t));
      sounds.erase(sounds.begin() + int64_t(i));
    }
  }
  // (What was taken for jingles are the songs of a DS game that has no others: LEGO Battles: Ninjago's are rounds of 8 and 16 seconds.)
  if (!album && small && music.empty()) {
    for (size_t i = 0; i < tunes.size();) {
      if (tunes[i].play < (hintOf(tunes[i].file) == Hint::Music ? 6.5 : 15)) { ++i; continue; }
      tunes[i].jingle = false;
      music.push_back(std::move(tunes[i])), tunes.erase(tunes.begin() + int64_t(i));
    }
  }
  // Still hardly a song: a game may keep them as films (the first Tony Hawk's Pro Skater on the Dreamcast: ten of two minutes,
  // the band in the picture). Three and more that are music from end to end are its songs.
  if (!album && std::count_if(music.begin(), music.end(), [&](const Track& t) { return !filmed(t); }) < 3) {
    std::vector<Track> songs;
    int asked = 0;
    for (const Entry& entry : std::vector<Entry>(files)) {
      if (extensionOf(entry.path) != "sfd" || entry.size < (4 << 20) || ++asked > 80) continue;
      if (step && !step(996, 1000)) return {};
      if (gCancel.load() || scanStopped()) return {};
      allow(30 << 20);
      const Entry* sound = container.find(entry.path + "/@film~sound.adx");
      std::vector<Track> one;
      if (sound) addStreams(container, *sound, false, one);
      if (one.empty()) continue;
      Track& t = one.front();
      t.title = tidy(baseName(entry.path)), t.play = playSeconds(t);
      if (t.play < 60 || t.play > 600) continue;
      const Heard heard = listen(container, t, 30);
      if (heard.silent || heard.pauses > 0.08 || heard.tone > kNoise) continue;
      t.music = true, t.gain = heard.gain, t.tone = float(heard.tone);
      songs.push_back(std::move(t));
    }
    if (songs.size() >= 3) music.insert(music.end(), std::make_move_iterator(songs.begin()), std::make_move_iterator(songs.end()));
  }
  if (int(sounds.size()) > kMaxSounds) {
    // Far too many to look through: keep the longest.
    std::nth_element(sounds.begin(), sounds.begin() + kMaxSounds, sounds.end(), [](const Track& a, const Track& b) { return a.play > b.play; });
    sounds.resize(size_t(kMaxSounds));
  }
  auto order = [](const Track& a, const Track& b) {
    const std::string fa = folderOf(a.file), fb = folderOf(b.file);
    if (fa != fb) return before(fa, fb);
    if (a.number && b.number && a.number != b.number) return a.number < b.number;
    // (Songs found by where they lie: that is written in hexadecimal. Their titles count them.)
    if (a.file.find("/@score~notes~") != std::string::npos && b.file.find("/@score~notes~") != std::string::npos && a.title != b.title) return before(a.title, b.title);
    if (chipSongPath(a.file) && chipSongPath(b.file)) return false;  // (as they were found)
    if (a.file != b.file) return before(a.file, b.file);
    // (A place's version of a song comes right behind the whole song.)
    if (a.codec == b.codec && a.codec == "N64 sequence" && a.subsong % kPlaceVersion != b.subsong % kPlaceVersion) return a.subsong % kPlaceVersion < b.subsong % kPlaceVersion;
    return a.subsong < b.subsong;
  };
  std::stable_sort(music.begin(), music.end(), order);
  std::stable_sort(sounds.begin(), sounds.end(), order);
  if (!tLoose.empty()) {
    // Rows of numbered pieces that the rules don't name: parts all the same.
    auto row = [](const Track& t) { std::string s; for (char c : t.title) if (!std::isdigit(static_cast<unsigned char>(c))) s += c; return s; };
    std::map<std::string, int> rows;
    for (const Track& t : tunes) ++rows[row(t)];
    for (size_t i = 0; i < tunes.size();) {
      if (rows[row(tunes[i])] < 4) { ++i; continue; }
      tunes[i].music = tunes[i].jingle = false;
      sounds.push_back(std::move(tunes[i])), tunes.erase(tunes.begin() + int64_t(i));
    }
  }
  // The short tunes come after the songs. (A soundtrack made by hand keeps its own order.)
  std::stable_sort(tunes.begin(), tunes.end(), order);
  music.insert(music.end(), std::make_move_iterator(tunes.begin()), std::make_move_iterator(tunes.end()));
  if (!album) joinSides(music), joinSides(sounds);
  if (!album) {
    std::lock_guard lock(container.noteLock);
    container.notes["engine word"] = std::make_shared<std::string>(engine);
  }
  if (!album && (news || !known) && !hasMusicThere(container)) {
    std::vector<Track> all = music;
    all.insert(all.end(), sounds.begin(), sounds.end());
    auto line = std::make_shared<std::string>(solutionLine(container, all, engine));
    std::lock_guard lock(container.noteLock);
    container.notes["solution line"] = line;
  }
  if (!album) dropCommonWords(music), dropCommonWords(sounds), tellApart(music);
  // Files named by a number of 16 hex digits say nothing (the .mus of Alien Syndrome or Survivor): numbered instead.
  auto numbered = [](std::vector<Track>& list, const char* word) {
    int n = 0;
    for (Track& t : list) {
      const std::string& s = t.title;
      if (s.size() == 16 && std::all_of(s.begin(), s.end(), [](char c) { return std::isxdigit(static_cast<unsigned char>(c)); })) t.title = std::string(word) + " " + std::to_string(++n);
    }
  };
  if (!album) numbered(music, "Song"), numbered(sounds, "Sound");
  // What listeners put right by hand.
  if (!album) moveByHand(container, music, sounds);
  music.insert(music.end(), std::make_move_iterator(sounds.begin()), std::make_move_iterator(sounds.end()));
  return music;
}

static void moveByHand(Container& container, std::vector<Track>& music, std::vector<Track>& sounds) {
  moveByHand(movedIn(container), &container, music, sounds);
}

static void moveByHand(const std::vector<Moved>& moves, Container* container, std::vector<Track>& music, std::vector<Track>& sounds) {
  for (const Moved& m : moves) {
    auto& from = m.music ? sounds : music;
    auto& to = m.music ? music : sounds;
    auto find = [&](std::vector<Track>& list) {
      auto at = std::find_if(list.begin(), list.end(), [&](const Track& t) { return t.subsong == m.subsong && t.file == m.file; });
      return at != list.end() ? at : std::find_if(list.begin(), list.end(), [&](const Track& t) { return t.title == m.title && std::fabs(t.play - m.seconds) < std::max(0.6, m.seconds * 0.015); });
    };
    if (m.gone) {
      // (A piece of a song that lies in full beside it, as a film plays it: left out.)
      for (auto* list : {&music, &sounds}) if (const auto it = find(*list); it != list->end()) { list->erase(it); break; }
      continue;
    }
    auto at = find(from);
    if (at == from.end()) {
      // (Between songs and jingles, which are in one list here.)
      if (m.music) if (auto there = find(music); there != music.end()) there->jingle = m.jingle;
      continue;
    }
    Track t = std::move(*at);
    from.erase(at);
    t.music = m.music, t.jingle = m.jingle;
    if (t.music && t.tone == 0 && container) {  // its level was not measured yet
      const Heard heard = listen(*container, t, 12);
      if (!heard.silent) t.gain = heard.gain, t.tone = float(heard.tone);
    }
    to.push_back(std::move(t));
  }
}

struct Player::State {
  std::shared_ptr<Container> game;  // the one inside this one that the song is from (first here: it goes last)
  libvgmstream_t* lib = nullptr;
  std::unique_ptr<SseqPlayer> sequence;
  std::unique_ptr<NwSeqPlayer> notes;
  std::unique_ptr<Mp2kPlayer> song;
  std::unique_ptr<N64Player> cartridge;
  std::unique_ptr<SaturnPlayer> saturn;
  std::unique_ptr<Ps2Player> score;
  std::unique_ptr<PackPlayer> pack;
  std::unique_ptr<PiecesPlayer> pieces;
  std::vector<int16_t> scratch;
  std::vector<float> left, right;  // Harmonix's songs: what each channel gives each side (empty: the first two as they are)
  bool forever = false, costly = false;
};

// A Saturn song for the player, through the same doors as the music packs (to be played ahead).
class SaturnPack : public PackPlayer {
public:
  explicit SaturnPack(std::unique_ptr<SaturnPlayer> p) : p_(std::move(p)) {}
  int rate() const override { return SaturnPlayer::kRate; }
  int render(int16_t* stereo, int frames) override { return p_->render(stereo, frames); }
  void seek(int64_t sample) override { p_->seek(sample); }
  int64_t position() const override { return p_->position(); }

private:
  std::unique_ptr<SaturnPlayer> p_;
};

// The same for a Dreamcast song kept as notes.
template <class Notes>
class NotesPack : public PackPlayer {
public:
  explicit NotesPack(std::unique_ptr<Notes> p) : p_(std::move(p)) {}
  int rate() const override { return Notes::kRate; }
  int render(int16_t* stereo, int frames) override { return p_->render(stereo, frames); }
  void seek(int64_t sample) override { p_->seek(sample); }
  int64_t position() const override { return p_->position(); }

private:
  std::unique_ptr<Notes> p_;
};

// The two sides of a song, each a song of its own in the game: the first is heard on the left, the second on the right.
class SidesPack : public PackPlayer {
public:
  SidesPack(std::unique_ptr<Player> left, std::unique_ptr<Player> right) : left_(std::move(left)), right_(std::move(right)) {}
  int rate() const override { return left_->sampleRate(); }
  int render(int16_t* stereo, int frames) override {
    const int got = left_->render(stereo, frames);
    if (got <= 0) return got;
    other_.assign(size_t(got) * 2, 0);
    for (int have = 0; have < got;) {
      const int more = right_->render(other_.data() + size_t(have) * 2, got - have);
      if (more <= 0) break;
      have += more;
    }
    for (size_t i = 0; i < size_t(got); ++i) {
      stereo[i * 2] = int16_t((int(stereo[i * 2]) + stereo[i * 2 + 1]) / 2);
      stereo[i * 2 + 1] = int16_t((int(other_[i * 2]) + other_[i * 2 + 1]) / 2);
    }
    return got;
  }
  void seek(int64_t sample) override { left_->seek(sample), right_->seek(sample); }
  int64_t position() const override { return left_->position(); }

private:
  std::unique_ptr<Player> left_, right_;
  std::vector<int16_t> other_;
};

// What the two sides are, as songs of their own; false when the path doesn't say so.
bool sidesOf(const Track& track, Track& left, Track& right) {
  const size_t mark = track.file.rfind(kBothSides);
  if (mark == std::string::npos) return false;
  left = right = track;
  left.file = track.file.substr(0, mark);
  left.channels = right.channels = 1;
  std::string rest = track.file.substr(mark + sizeof kBothSides - 1);
  if (rest.empty()) return false;
  std::replace(rest.begin(), rest.end(), '|', '/');
  if (rest[0] == '+') right.file = left.file, right.subsong = left.subsong + std::max(1, std::atoi(rest.c_str() + 1));
  else right.file = folderOf(left.file.substr(0, madeUp(left.file, true))) + rest;
  return true;
}

void Player::playAhead() {
  State& s = *state_;
  if (s.forever) return;
  if (s.saturn) s.pack = gamemusic::playAhead(std::make_unique<SaturnPack>(std::move(s.saturn)));
  else if (s.pack && s.costly) s.pack = gamemusic::playAhead(std::move(s.pack));
}

Player::Player(Container& container, const Track& track, bool loopForever) : state_(std::make_unique<State>()) {
  state_->forever = loopForever;
  if (track.file.find(kInnerGame) != std::string::npos) {
    Track own = track;
    if (auto game = innerGame(container, track.file, own.file)) {
      Player inside(*game, own, loopForever);
      state_ = std::move(inside.state_);  // (a game inside that one is kept by it)
      state_->game = std::move(game);
    }
    return;
  }
  if (Track left, right; sidesOf(track, left, right)) {
    auto a = std::make_unique<Player>(container, left, loopForever), b = std::make_unique<Player>(container, right, loopForever);
    if (a->ok() && b->ok() && a->sampleRate() == b->sampleRate()) state_->pack = std::make_unique<SidesPack>(std::move(a), std::move(b));
    return;
  }
  const Entry* entry = container.find(track.file);
  if (!entry) return;
  const std::string kind = extensionOf(track.file);
  if (kind == "gba") {
    auto source = container.open(*entry);
    const auto songs = source ? mp2kSongs(*source) : std::vector<uint32_t>{};
    if (track.subsong >= 1 && size_t(track.subsong) <= songs.size()) {
      state_->song = std::make_unique<Mp2kPlayer>(source, songs[size_t(track.subsong - 1)], loopForever ? 100000 : 2, 8.0);
      if (!state_->song->ok()) state_->song.reset();
    }
    return;
  }
  if (kind == "n64") {
    auto source = container.open(*entry);
    if (auto rom = source ? n64Rom(*source, cartridgeRecipe(container)) : nullptr) {
      for (const N64Song& song : n64Songs(*rom)) {
        if (song.number != track.subsong) continue;
        state_->cartridge = std::make_unique<N64Player>(rom, song, loopForever ? 100000 : 2, 8.0, playerVersion(container));
        if (!state_->cartridge->ok()) state_->cartridge.reset();
        break;
      }
    }
    return;
  }
  if (kind == "satseq") {
    if (SaturnSong song; saturnSongFrom(track.file, song)) {
      state_->saturn = std::make_unique<SaturnPlayer>(container, song, loopForever ? 100000 : 2, 8.0);
      if (!state_->saturn->ok()) state_->saturn.reset();
    }
    return;
  }
  if (kind == "ps2score") {
    state_->score = std::make_unique<Ps2Player>(openScore(container, track.file), loopForever ? 100000 : 2, 8.0);
    if (!state_->score->ok()) state_->score.reset();
    return;
  }
  if (kind == "eapieces") {
    const size_t mark = track.file.rfind("/@song~");
    const bool cut = mark != std::string::npos && track.file.compare(mark + 7, 1, "c") == 0;
    const auto songs = mark == std::string::npos ? std::vector<EaSong>() : cut ? eaParts(container, track.file.substr(0, mark)) : eaSongs(container, track.file.substr(0, mark));
    const int number = mark == std::string::npos ? 0 : std::atoi(track.file.c_str() + mark + (cut ? 8 : 7));
    if (number < 1 || size_t(number) > songs.size()) return;
    state_->pieces = std::make_unique<PiecesPlayer>(container, songs[size_t(number - 1)], loopForever);
    if (!state_->pieces->ok()) state_->pieces.reset();
    return;
  }
  if (msbFile(track.file) && track.subsong > 0) {
    auto p = std::make_unique<MsbPlayer>(container, *entry, track.subsong - 1, loopForever ? 100000 : 2, 8.0, !tListening);
    if (p->ok()) state_->pack = std::make_unique<NotesPack<MsbPlayer>>(std::move(p));
    if (state_->pack) return;
  }
  if (track.subsong > 0 && isDreamcast(container) && dtpkFile(container, *entry)) {
    auto p = std::make_unique<DtpkPlayer>(container, *entry, track.subsong - 1, loopForever ? 100000 : 2, 8.0, !tListening);
    if (p->ok()) state_->pack = std::make_unique<NotesPack<DtpkPlayer>>(std::move(p));
    if (state_->pack) return;
  }
  if (kind == "sdat") {
    state_->sequence = std::make_unique<SseqPlayer>(container.open(*entry), track.subsong - 1, loopForever ? 100000 : 2, 8.0);
    if (!state_->sequence->ok()) state_->sequence.reset();
    return;
  }
  if (track.subsong > 0) if (const auto library = itLibrary(container, *entry)) {
    auto p = std::make_unique<ItPlayer>(library->song(size_t(track.subsong - 1)), loopForever ? 0 : 2, 8.0);
    if (p->ok()) state_->pack = std::make_unique<NotesPack<ItPlayer>>(std::move(p));
    return;
  }
  if (track.subsong > 0) if (const auto game = dseGame(container, *entry)) {
    if (auto p = dsePlayer(*game, entry->path, size_t(track.subsong) - 1, loopForever ? 0 : 2, 8.0, true)) state_->pack = std::make_unique<NotesPack<DsePlayer>>(std::move(p));
    return;
  }
  if (track.subsong > 0) if (const auto set = rowSet(container, *entry)) {
    auto p = xmPlayer(xmSetSong(*set, size_t(track.subsong) - 1), loopForever ? 0 : 2, 8.0, true);
    if (p && p->ok()) state_->pack = std::make_unique<RowPack>(std::move(p));
    return;
  }
  if (track.subsong > 0) if (const auto song = lsRows(container, *entry)) {
    auto p = xmPlayer(song, loopForever ? 0 : 2, 8.0, true);
    if (p && p->ok()) state_->pack = std::make_unique<RowPack>(std::move(p));
    return;
  }
  if (track.subsong > 0) if (const RowSong song = rowSong(container, *entry); song.xm || song.module) {
    if (song.xm) {
      auto p = xmPlayer(song.xm, loopForever ? 0 : 2, 8.0, true);
      if (p && p->ok()) state_->pack = std::make_unique<RowPack>(std::move(p));
    } else {
      state_->pack = std::make_unique<SongPlayer<ModulePlayer>>(std::make_unique<ModulePlayer>(song.module), song.module->seconds, song.module->loop, loopForever);
    }
    return;
  }
  if (nwArchiveFile(kind)) {
    if (auto archive = nwArchive(container, *entry)) state_->notes = std::make_unique<NwSeqPlayer>(std::move(archive), track.subsong - 1, loopForever ? 100000 : 2, 8.0);
    if (state_->notes && !state_->notes->ok()) state_->notes.reset();
    return;
  }
  if (jaiSetup(*entry)) {
    if (auto archive = jaiArchive(container, *entry)) {
      auto p = std::make_unique<JaiSeqPlayer>(std::move(archive), track.subsong - 1, loopForever ? 100000 : 2, 8.0);
      if (p->ok()) state_->pack = std::make_unique<JaiPack>(std::move(p));
    }
    return;
  }
  if (track.subsong > 0 && (((kind == "samp" || kind == "sam" || musyxPackKind(kind)) && musyxSamples(container)) || (musyxAlone(entry->path, kind) && container.find("&&systemdata/main.dol")) || (kind.empty() && musyxNameless(container)->path == entry->path) || musyxLevelled(container, *entry))) {
    if (auto archive = musyxArchive(container, *entry)) {
      auto p = std::make_unique<MusyxPlayer>(std::move(archive), track.subsong - 1, loopForever ? 100000 : 2, 8.0, playerVersion(container));
      if (p->ok()) state_->pack = std::make_unique<MusyxPack>(std::move(p));
      return;
    }
  }
  if (track.subsong > 0 && synFile(kind) && container.find("&&systemdata/main.dol")) {
    const auto parts = synParts(container, *entry);
    if (size_t(track.subsong) <= parts.size()) {
      auto p = std::make_unique<SynPlayer>(openSyn(parts[size_t(track.subsong - 1)]), loopForever ? 100000 : 2, 8.0);
      if (p->ok()) state_->pack = std::make_unique<SynPack>(std::move(p));
      return;
    }
  }
  if (track.subsong > 0 && dosSongFile(container, track.file)) {
    state_->pack = openDosSong(container, *entry, track.subsong - 1, loopForever, tListening);
    if (state_->pack) return;
  }
  if (arduProgram(track.file)) {
    state_->pack = openArduSong(container.open(*entry), track.subsong, loopForever);
    return;
  }
  if (picoCart(track.file)) {
    state_->pack = openPicoSong(container.open(*entry), track.subsong - 1, loopForever);
    return;
  }
  if (nxRulesFile(track.file)) {
    if (auto rules = NxRules::of(container, *entry)) {
      auto p = std::make_unique<NxPlayer>(container, std::move(rules), track.subsong, loopForever);
      if (p->ok()) state_->pack = std::move(p);
    }
    return;
  }
  if (packFile(track.file)) {
    state_->pack = openPack(container, *entry, std::max(0, track.subsong - 1), loopForever);
    state_->costly = packCostly(track.file);
    if (state_->pack) return;
  }
  // One stream of a raw CD file is read as a file of its own (see xaIndex).
  int subsong = track.subsong;
  libstreamfile_t* file = subsong >= 1 ? openXa(container, *entry, subsong) : nullptr;
  if (file) subsong = 0;
  else file = openBuffered(container, *entry);
  if (!file) return;
  libvgmstream_config_t cfg = config(loopForever);
  // A Harmonix song: each instrument on channels of its own, mixed here as the game's song list says.
  const bool stems = kind == "mogg" || kind == "vgs";
  // (To study a song: CHPAIR=2,3 plays only its third and fourth track, left and right.)
  const char* pair = std::getenv("CHPAIR");
  if (stems || pair) cfg.auto_downmix_channels = 0;
  state_->lib = libvgmstream_create(file, subsong, &cfg);
  // More than two tracks, and no word on which speaker each is for: see sideMix.
  if (!stems && !pair && state_->lib && state_->lib->format->input_channels > 2 && !std::strstr(state_->lib->format->layout_name, "layered")) {
    cfg.auto_downmix_channels = 0;
    libvgmstream_t* all = libvgmstream_create(file, subsong, &cfg);
    // (The layout is asked here: once mixed down the library forgets it.)
    if (all && !all->format->channel_layout && sideMix(container.open(*entry).get(), all, state_->left, state_->right)) std::swap(state_->lib, all);
    else state_->left.clear(), state_->right.clear();
    if (all) libvgmstream_free(all);
  }
  libstreamfile_close(file);
  if (int a = 0, b = 0; pair && state_->lib && std::sscanf(pair, "%d,%d", &a, &b) == 2) {
    const int all = state_->lib->format->channels;
    state_->left.assign(size_t(all), 0), state_->right.assign(size_t(all), 0);
    if (a >= 0 && a < all) state_->left[size_t(a)] = 1;
    if (b >= 0 && b < all) state_->right[size_t(b)] = 1;
    return;
  }
  if (stems && state_->lib && !harmonixMix(container, track.file, state_->lib->format->channels, state_->left, state_->right)) state_->left.clear();
}

Player::~Player() {
  if (state_ && state_->lib) libvgmstream_free(state_->lib);
}

bool Player::ok() const { return state_->lib || state_->sequence || state_->notes || state_->song || state_->cartridge || state_->saturn || state_->score || state_->pack || state_->pieces; }

int Player::sampleRate() const {
  if (state_->sequence) return SseqPlayer::kRate;
  if (state_->notes) return NwSeqPlayer::kRate;
  if (state_->song) return Mp2kPlayer::kRate;
  if (state_->cartridge) return state_->cartridge->rate();
  if (state_->saturn) return state_->saturn->rate();
  if (state_->score) return Ps2Player::kRate;
  if (state_->pack) return state_->pack->rate();
  if (state_->pieces) return state_->pieces->rate();
  return state_->lib ? state_->lib->format->sample_rate : 0;
}

bool Player::ready(int ms) { return !state_->pack || state_->pack->ready(ms); }
bool Player::recorded() const { return state_->lib || state_->pieces; }

int Player::render(int16_t* stereo, int frames) {
  if (frames <= 0) return 0;
  if (state_->sequence) return state_->sequence->render(stereo, frames);
  if (state_->notes) return state_->notes->render(stereo, frames);
  if (state_->song) return state_->song->render(stereo, frames);
  if (state_->cartridge) return state_->cartridge->render(stereo, frames);
  if (state_->saturn) return state_->saturn->render(stereo, frames);
  if (state_->score) return state_->score->render(stereo, frames);
  if (state_->pack) return state_->pack->render(stereo, frames);
  if (state_->pieces) return state_->pieces->render(stereo, frames);
  if (!state_->lib || state_->lib->decoder->done) return 0;
  const size_t channels = size_t(state_->lib->format->channels);
  state_->scratch.resize(size_t(frames) * channels);
  if (libvgmstream_fill(state_->lib, state_->scratch.data(), frames) < 0) return 0;
  const int produced = state_->lib->decoder->buf_samples;
  if (!state_->left.empty() && state_->left.size() == channels) {
    for (size_t i = 0; i < size_t(std::max(0, produced)); ++i) {
      float l = 0, r = 0;
      const int16_t* in = &state_->scratch[i * channels];
      for (size_t c = 0; c < channels; ++c) l += in[c] * state_->left[c], r += in[c] * state_->right[c];
      // Above 90% the parts are rounded off instead of cut (a drum hit on four drum tracks at once), so they never click.
      auto soft = [](float x) {
        const float a = std::fabs(x), knee = 29490.f, room = 32767.f - 29490.f;
        return a <= knee ? x : std::copysign(knee + room * std::tanh((a - knee) / room), x);
      };
      stereo[i * 2] = int16_t(soft(l));
      stereo[i * 2 + 1] = int16_t(soft(r));
    }
    return produced;
  }
  for (size_t i = 0; i < size_t(std::max(0, produced)); ++i) {
    const int16_t left = state_->scratch[i * channels];
    stereo[i * 2] = left;
    stereo[i * 2 + 1] = channels > 1 ? state_->scratch[i * channels + 1] : left;
  }
  return produced;
}

void Player::seek(int64_t sample) {
  sample = std::max<int64_t>(0, sample);
  if (state_->sequence) return state_->sequence->seek(sample);
  if (state_->notes) return state_->notes->seek(sample);
  if (state_->song) return state_->song->seek(sample);
  if (state_->cartridge) return state_->cartridge->seek(sample);
  if (state_->saturn) return state_->saturn->seek(sample);
  if (state_->score) return state_->score->seek(sample);
  if (state_->pack) return state_->pack->seek(sample);
  if (state_->pieces) return state_->pieces->seek(sample);
  if (!state_->lib) return;
  if (state_->lib->decoder->done) libvgmstream_reset(state_->lib);
  libvgmstream_seek(state_->lib, sample);
}

int64_t Player::position() const {
  if (state_->sequence) return state_->sequence->position();
  if (state_->notes) return state_->notes->position();
  if (state_->song) return state_->song->position();
  if (state_->cartridge) return state_->cartridge->position();
  if (state_->saturn) return state_->saturn->position();
  if (state_->score) return state_->score->position();
  if (state_->pack) return state_->pack->position();
  if (state_->pieces) return state_->pieces->position();
  return state_->lib ? libvgmstream_get_play_position(state_->lib) : 0;
}

} // namespace gamemusic
