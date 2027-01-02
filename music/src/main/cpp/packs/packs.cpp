#include "packs.h"

#include "../gamemusic/paula_song.h"
#include "../chips/gba_songs.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <climits>
#include <condition_variable>
#include <cstdint>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <thread>
#include <strings.h>
#ifdef __linux__
#include <sched.h>
#include <sys/resource.h>
#endif

#include <gme/gme.h>
#include <gme/Chip_Log.h>

#include <player/playera.hpp>
#include <player/gymplayer.hpp>
#include <player/droplayer.hpp>
#include <player/s98player.hpp>
#include <player/vgmplayer.hpp>
#include <utils/MemoryLoader.h>

extern "C" {
#include <psflib.h>
#include <usf/usf.h>
}

namespace gamemusic {

namespace {

constexpr int kRate = 44100;
constexpr int kFade = 8;

bool bytesOf(Container& container, const Entry& entry, std::vector<uint8_t>& out) {
  if (entry.size <= 0 || entry.size > (128 << 20)) return false;
  auto source = container.open(entry);
  if (!source) return false;
  out.resize(size_t(source->size()));
  return source->read(0, out.data(), out.size());
}

bool oneOf(const std::string& kind, std::initializer_list<const char*> kinds) {
  return std::any_of(kinds.begin(), kinds.end(), [&](const char* k) { return kind == k; });
}

bool gmeFile(const std::string& kind) { return oneOf(kind, {"nsf", "nsfe", "spc", "gbs", "hes", "kss", "sap", "ay"}); }
bool vgmFile(const std::string& kind) { return oneOf(kind, {"vgm", "vgz", "s98", "dro", "gym"}); }
bool usfFile(const std::string& kind) { return oneOf(kind, {"usf", "miniusf"}); }
bool gbaFile(const std::string& kind) { return kind == "gbasong"; }
bool psfFile(const std::string&) { return false; }

// --- NES, SNES, Game Boy, PC Engine, MSX ... ---

// Lists that name one song each ("03 A-Type Music.m3u": DMG-TRA-0.gbs::GBS,2,A-Type Music - Author - Game - (c),0:01:17,,0:0:10),
// as Game Boy sets come: joined into the one list the library reads. What no list names is left out: the lists are the
// set's songs (the rest are copies in another version of the game, and sound effects).
std::string joinedList(Container& container, const Entry& entry, Music_Emu* emu) {
  const std::string name = entry.path.substr(entry.path.find_last_of('/') + 1);
  const std::string folder = entry.path.substr(0, entry.path.size() - name.size());
  std::vector<const Entry*> lists;
  for (const Entry& e : container.files()) {
    if (e.size > 0 && e.size < 8192 && extensionOf(e.path) == "m3u" && e.path.compare(0, folder.size(), folder) == 0) lists.push_back(&e);
  }
  if (lists.empty()) return "";
  std::sort(lists.begin(), lists.end(), [](const Entry* a, const Entry* b) { return a->path < b->path; });
  std::string author;
  gme_info_t* info = nullptr;
  if (!gme_track_info(emu, &info, 0) && info) {
    author = info->author;
    gme_free_info(info);
  }
  struct Line { long track; bool hex; std::string type, rest; };
  std::vector<Line> lines;
  for (const Entry* list : lists) {
    std::vector<uint8_t> bytes;
    if (!bytesOf(container, *list, bytes)) continue;
    const std::string text(bytes.begin(), bytes.end());
    for (size_t at = 0; at < text.size();) {
      size_t end = text.find('\n', at);
      if (end == std::string::npos) end = text.size();
      std::string line = text.substr(at, end - at);
      at = end + 1;
      while (!line.empty() && std::isspace(static_cast<unsigned char>(line.back()))) line.pop_back();
      if (line.size() < name.size() + 4 || line[0] == '#' || strncasecmp(line.c_str(), name.c_str(), name.size()) || line.compare(name.size(), 2, "::")) continue;
      const size_t type = name.size() + 2, comma = line.find(',', type);
      if (comma == std::string::npos) continue;
      const size_t next = line.find(',', comma + 1);
      std::string number = line.substr(comma + 1, next == std::string::npos ? std::string::npos : next - comma - 1);
      if (number.empty()) continue;
      Line found;
      found.hex = number[0] == '$';
      found.track = std::strtol(number.c_str() + (found.hex ? 1 : 0), nullptr, found.hex ? 16 : 10);
      found.type = line.substr(type, comma - type);
      found.rest = next == std::string::npos ? "" : line.substr(next + 1);
      // "Title - Author - Game - (c) 1989 Maker": only the title is wanted.
      size_t title = 0;
      while (title < found.rest.size() && found.rest[title] != ',') title += found.rest[title] == '\\' ? 2 : 1;
      title = std::min(title, found.rest.size());
      size_t cut = author.empty() ? std::string::npos : found.rest.find(" - " + author);
      if (cut == std::string::npos) {
        // The list is called what its song is ("03 A-Type Music.m3u"), so its credits begin where that name ends.
        std::string called = list->path.substr(list->path.find_last_of('/') + 1);
        called.resize(called.size() - 4);
        const size_t figures = called.find_first_not_of("0123456789 .-_");
        if (figures != std::string::npos && figures > 0) called.erase(0, figures);
        if (called.size() >= 2 && !strncasecmp(called.c_str(), found.rest.c_str(), 2)) cut = found.rest.find(" - ", called.size() - std::min<size_t>(3, called.size() - 1));
      }
      if (cut != std::string::npos && cut > 0 && cut < title) found.rest.erase(cut, title - cut);
      lines.push_back(std::move(found));
    }
  }
  if (lines.empty()) return "";
  // Plain numbers count from 1 (as the library reads them), unless a 0 shows that this set counts from 0.
  bool fromZero = false;
  for (const Line& l : lines) fromZero = fromZero || (!l.hex && l.track == 0) || l.type == "KSS";
  const int count = gme_track_count(emu);
  std::string out;
  char text[64];
  for (const Line& l : lines) {
    const long index = l.hex || fromZero ? l.track : l.track - 1;
    if (index < 0 || index >= count) continue;
    std::snprintf(text, sizeof text, ",$%lX,", index);
    out += name + "::" + l.type + text + l.rest + "\n";
  }
  return out;
}

class GmePlayer : public PackPlayer {
public:
  static Music_Emu* load(Container& container, const Entry& entry) {
    std::vector<uint8_t> bytes;
    Music_Emu* emu = nullptr;
    if (!bytesOf(container, entry, bytes) || gme_open_data(bytes.data(), long(bytes.size()), &emu, kRate)) return nullptr;
    // A playlist of the same name carries the names and lengths.
    const size_t dot = entry.path.find_last_of('.');
    if (const Entry* list = container.find(entry.path.substr(0, dot) + ".m3u")) {
      std::vector<uint8_t> text;
      if (bytesOf(container, *list, text)) gme_load_m3u_data(emu, text.data(), long(text.size()));
    } else {
      const std::string joined = joinedList(container, entry, emu);
      if (!joined.empty()) gme_load_m3u_data(emu, joined.data(), long(joined.size()));
    }
    return emu;
  }
  GmePlayer(Music_Emu* emu, int song, int64_t play, int fade, bool forever) : emu_(emu), play_(forever ? -1 : play), fade_(fade) {
    gme_enable_accuracy(emu_, 1);
    gme_set_autoload_playback_limit(emu_, 0);
    gme_ignore_silence(emu_, forever ? 1 : 0);
    good_ = gme_start_track(emu_, song) == nullptr;
  }
  ~GmePlayer() override { gme_delete(emu_); }
  bool good() const { return good_; }
  int rate() const override { return kRate; }
  int render(int16_t* stereo, int frames) override {
    const int64_t at = position();
    if (play_ >= 0) frames = int(std::min<int64_t>(frames, play_ - at));
    if (frames <= 0 || gme_track_ended(emu_) || gme_play(emu_, frames * 2, stereo)) return 0;
    const int64_t fadeFrom = play_ - int64_t(fade_) * kRate;
    if (play_ >= 0 && fade_ > 0 && at + frames > fadeFrom) {
      for (int i = 0; i < frames; ++i) {
        const double left = std::clamp(double(play_ - at - i) / (fade_ * kRate), 0.0, 1.0);
        stereo[i * 2] = int16_t(stereo[i * 2] * left), stereo[i * 2 + 1] = int16_t(stereo[i * 2 + 1] * left);
      }
    }
    return frames;
  }
  void seek(int64_t sample) override { gme_seek_samples(emu_, int(std::max<int64_t>(0, sample) * 2)); }
  int64_t position() const override { return gme_tell_samples(emu_) / 2; }

private:
  Music_Emu* emu_;
  int64_t play_;
  int fade_;
  bool good_ = false;
};

// How long a song of a list without lengths is (NES and Game Boy files: the whole game in one, nothing said of any song).
// The song's program is run without sound and what it tells the sound chip is noted, sixty times a second; where that
// begins to repeat for good is where the song goes back to, and a song that only repeats "nothing new" has ended.
struct ChipLength { double intro = 0, loop = 0; bool known = false; };

// The first moment from which [v] repeats to its end, and after how many steps.
bool repeats(const std::vector<uint64_t>& v, size_t least, size_t& from, size_t& period) {
  const size_t n = v.size();
  if (n < least * 2) return false;
  // z[p]: how far back from the end the list is the same as itself p steps earlier.
  std::vector<uint32_t> z(n, 0);
  const auto at = [&](size_t i) { return v[n - 1 - i]; };
  size_t left = 0, right = 0, best = SIZE_MAX;
  for (size_t i = 1; i < n; ++i) {
    size_t k = i < right ? std::min<size_t>(right - i, z[i - left]) : 0;
    while (i + k < n && at(k) == at(i + k)) ++k;
    z[i] = uint32_t(k);
    if (i + k > right) left = i, right = i + k;
    if (k >= std::max(i, least) && n - k < best) best = n - k, period = i, from = n - i - k;
  }
  return best != SIZE_MAX;
}

ChipLength chipLength(Music_Emu* emu, int song) {
  ChipLength found;
  Chip_Log log;
  struct Noting { Noting(Chip_Log* l) { chip_log = l; } ~Noting() { chip_log = nullptr; } } noting(&log);
  gme_ignore_silence(emu, 1);
  gme_set_autoload_playback_limit(emu, 0);
  if (gme_start_track(emu, song)) return found;
  for (const int seconds : {60, 150, 330, 660}) {
    if (scanStopped() || gme_seek_samples(emu, seconds * kRate * 2) || log.all.size() < 600) break;
    const double frame = double(gme_tell_samples(emu)) / 2 / kRate / double(log.all.size());
    const size_t tenSeconds = size_t(10 / frame);
    size_t from = 0, period = 0;
    // (Some programs never repeat to the letter: a vibrato that runs on. Their notes do.)
    if (!repeats(log.all, tenSeconds, from, period) && !repeats(log.notes, tenSeconds * 2, from, period)) continue;
    found.known = true;
    found.intro = double(from) * frame;
    found.loop = double(period) * frame;
    if (found.loop < 2) found.intro += found.loop + 0.5, found.loop = 0;  // over (or one held sound)
    break;
  }
  return found;
}

// The last lengths worked out: a song is measured when its game is looked through and once more when it is played.
ChipLength chipLengthOf(Container& container, const Entry& entry, Music_Emu* emu, int song) {
  static std::mutex lock;
  static std::map<std::pair<uint64_t, int>, ChipLength> known;
  std::vector<uint8_t> bytes;
  if (!bytesOf(container, entry, bytes)) return {};
  uint64_t print = 14695981039346656037ull;
  for (const uint8_t b : bytes) print = (print ^ b) * 1099511628211ull;
  const auto key = std::make_pair(print, song);
  {
    std::lock_guard<std::mutex> hold(lock);
    const auto it = known.find(key);
    if (it != known.end()) return it->second;
  }
  const ChipLength length = chipLength(emu, song);
  std::lock_guard<std::mutex> hold(lock);
  if (known.size() > 4000) known.clear();
  if (length.known) known[key] = length;
  return length;
}

bool lengthless(const std::string& kind, const gme_info_t* info) {
  return info->length <= 0 && info->loop_length <= 0 && oneOf(kind, {"nsf", "nsfe", "gbs"});
}

void gmeSongs(Container& container, const Entry& entry, std::vector<PackSong>& songs) {
  Music_Emu* emu = GmePlayer::load(container, entry);
  if (!emu) return;
  const int count = gme_track_count(emu);
  for (int i = 0; i < count && i < 512; ++i) {
    gme_info_t* info = nullptr;
    if (gme_track_info(emu, &info, i) || !info) continue;
    PackSong song;
    song.title = info->song;
    song.artist = info->author;
    song.game = info->game;
    if (song.title.empty() && count > 1) song.title = "Track " + std::to_string(i + 1);
    const int64_t ms = info->play_length > 0 ? info->play_length : 150000;
    song.samples = ms * kRate / 1000;
    if (info->loop_length > 0 && info->intro_length >= 0) {
      song.loopStart = int64_t(info->intro_length) * kRate / 1000;
      song.loopEnd = song.loopStart + int64_t(info->loop_length) * kRate / 1000;
    }
    song.play = song.samples + int64_t(kFade) * kRate;
    if (lengthless(extensionOf(entry.path), info) && !scanStopped()) {
      const ChipLength length = chipLengthOf(container, entry, emu, i);
      if (length.known) {
        song.samples = int64_t((length.intro + length.loop * 2) * kRate);
        song.loopStart = length.loop > 0 ? int64_t(length.intro * kRate) : 0;
        song.loopEnd = length.loop > 0 ? int64_t((length.intro + length.loop) * kRate) : 0;
        song.play = song.samples + (length.loop > 0 ? int64_t(kFade) * kRate : 0);
      }
    }
    songs.push_back(std::move(song));
    gme_free_info(info);
  }
  gme_delete(emu);
}

// --- VGM: Mega Drive, Master System, PC Engine, arcade boards ... ---

class ChipPlayer : public PackPlayer {
public:
  ChipPlayer(Container& container, const Entry& entry, bool forever) {
    if (!bytesOf(container, entry, bytes_)) return;
    player_.RegisterPlayerEngine(new VGMPlayer);
    player_.RegisterPlayerEngine(new S98Player);
    player_.RegisterPlayerEngine(new DROPlayer);
    player_.RegisterPlayerEngine(new GYMPlayer);
    if (player_.SetOutputSettings(kRate, 2, 16, 4096)) return;
    PlayerA::Config config = player_.GetConfiguration();
    config.masterVol = 0x10000;
    config.loopCount = forever ? 0 : 2;
    config.fadeSmpls = kFade * kRate;
    config.endSilenceSmpls = kRate / 2;
    config.pbSpeed = 1.0;
    player_.SetConfiguration(config);
    loader_ = MemoryLoader_Init(bytes_.data(), UINT32(bytes_.size()));
    if (!loader_) return;
    DataLoader_SetPreloadBytes(loader_, 0x100);
    if (DataLoader_Load(loader_) || player_.LoadFile(loader_)) return;
    loaded_ = true;
    PlayerBase* engine = player_.GetPlayer();
    if (!forever && engine->GetPlayerType() == FCC_VGM) {
      player_.SetLoopCount(std::max<UINT32>(1, static_cast<VGMPlayer*>(engine)->GetModifiedLoopCount(2)));
    }
    good_ = player_.Start() == 0;
  }
  ~ChipPlayer() override {
    if (good_) player_.Stop();
    if (loaded_) player_.UnloadFile();
    player_.UnregisterAllPlayers();
    if (loader_) DataLoader_Deinit(loader_);
  }
  bool good() const { return good_; }
  int rate() const override { return kRate; }
  int render(int16_t* stereo, int frames) override {
    if (player_.GetState() & PLAYSTATE_FIN) return 0;
    int done = 0;
    while (done < frames && !(player_.GetState() & PLAYSTATE_FIN)) {
      const UINT32 bytes = player_.Render(UINT32(std::min(frames - done, 2048)) * 4, stereo + done * 2);
      if (bytes == 0) break;
      level(stereo + done * 2, int(bytes / 4));
      done += int(bytes / 4);
    }
    return done;
  }
  void seek(int64_t sample) override { player_.Seek(PLAYPOS_SAMPLE, UINT32(std::max<int64_t>(0, sample))); }
  int64_t position() const override { return player_.GetCurPos(PLAYPOS_SAMPLE); }
  void info(PackSong& song) {
    PlayerBase* engine = player_.GetPlayer();
    for (const char* const* tag = engine->GetTags(); tag && *tag; tag += 2) {
      const std::string name = tag[0], value = tag[1] ? tag[1] : "";
      if (name == "TITLE") song.title = value;
      else if (name == "ARTIST") song.artist = value;
      else if (name == "GAME") song.game = value;
      else if (name == "TITLE-JPN" && song.title.empty()) song.title = value;
    }
    const UINT32 total = engine->Tick2Sample(engine->GetTotalTicks()), loop = engine->Tick2Sample(engine->GetLoopTicks());
    song.samples = total;
    if (loop > 0) song.loopStart = int64_t(total) - loop, song.loopEnd = total;
    song.play = int64_t(player_.GetTotalTime(PLAYTIME_LOOP_INCL | PLAYTIME_WITH_FADE) * kRate);
  }

private:
  std::vector<uint8_t> bytes_;
  PlayerA player_;
  DATA_LOADER* loader_ = nullptr;
  bool loaded_ = false, good_ = false;

  // Some chips (a Famicom's) swing on one side of silence only: back to the middle, as the console's own output does.
  double was_[2] = {}, out_[2] = {};
  bool begun_ = false;
  void level(int16_t* stereo, int frames) {
    for (int i = 0; i < frames; ++i) {
      for (int c = 0; c < 2; ++c) {
        const double x = stereo[i * 2 + c];
        if (!begun_) was_[c] = x;
        out_[c] = x - was_[c] + 0.9993 * out_[c], was_[c] = x;
        stereo[i * 2 + c] = int16_t(std::lround(std::clamp(out_[c], -32768.0, 32767.0)));
      }
      begun_ = true;
    }
  }
};

// --- Nintendo 64 ---

struct UsfFile {
  std::shared_ptr<Source> source;
  int64_t at = 0;
};

struct UsfLoad {
  Container* container;
  void* state = nullptr;
  PackSong song;
  int64_t length = 0, fade = 0;
  bool compare = false, full = false;
};

int64_t milliseconds(const char* text) {
  double total = 0, part = 0, scale = 0;
  for (const char* p = text; *p; ++p) {
    if (*p == ':') total = (total + part) * 60, part = 0, scale = 0;
    else if (*p == '.' || *p == ',') scale = 0.1;
    else if (*p >= '0' && *p <= '9') scale > 0 ? (part += (*p - '0') * scale, scale /= 10) : part = part * 10 + (*p - '0');
  }
  return int64_t((total + part) * 1000);
}

int usfInfo(void* context, const char* name, const char* value) {
  auto* load = static_cast<UsfLoad*>(context);
  if (!strcasecmp(name, "length")) load->length = milliseconds(value);
  else if (!strcasecmp(name, "fade")) load->fade = milliseconds(value);
  else if (!strcasecmp(name, "title")) load->song.title = value;
  else if (!strcasecmp(name, "artist")) load->song.artist = value;
  else if (!strcasecmp(name, "game")) load->song.game = value;
  else if (!strcasecmp(name, "_enablecompare") && *value) load->compare = true;
  else if (!strcasecmp(name, "_enablefifofull") && *value) load->full = true;
  return 0;
}

int usfSection(void* context, const uint8_t* exe, size_t exeSize, const uint8_t* reserved, size_t reservedSize) {
  if (exe && exeSize > 0) return -1;
  return usf_upload_section(static_cast<UsfLoad*>(context)->state, reserved, reservedSize);
}

// A set's files, read out of where the set is (a folder, a zip): psflib asks for the libraries a song names.
psf_file_callbacks setFiles(Container& container) {
  psf_file_callbacks files{};
  files.path_separators = "\\/:";
  files.context = &container;
  files.fopen = [](void* context, const char* path) -> void* {
    auto* where = static_cast<Container*>(context);
    const Entry* e = where->find(path);
    auto source = e ? where->open(*e) : nullptr;
    return source ? new UsfFile{std::move(source), 0} : nullptr;
  };
  files.fread = [](void* out, size_t size, size_t count, void* handle) -> size_t {
    auto* f = static_cast<UsfFile*>(handle);
    const int64_t take = std::min<int64_t>(int64_t(size * count), f->source->size() - f->at);
    if (take <= 0 || size == 0 || !f->source->read(f->at, out, size_t(take))) return 0;
    f->at += take;
    return size_t(take) / size;
  };
  files.fseek = [](void* handle, int64_t offset, int whence) {
    auto* f = static_cast<UsfFile*>(handle);
    f->at = (whence == SEEK_SET ? 0 : whence == SEEK_CUR ? f->at : f->source->size()) + offset;
    return f->at < 0 ? -1 : 0;
  };
  files.fclose = [](void* handle) { delete static_cast<UsfFile*>(handle); return 0; };
  files.ftell = [](void* handle) { return long(static_cast<UsfFile*>(handle)->at); };
  return files;
}

bool usfLoad(Container& container, const Entry& entry, UsfLoad& load, bool whole) {
  load.container = &container;
  psf_file_callbacks files = setFiles(container);
  if (whole) return psf_load(entry.path.c_str(), &files, 0x21, usfSection, &load, usfInfo, &load, 1, nullptr, nullptr) > 0;
  return psf_load(entry.path.c_str(), &files, 0x21, nullptr, nullptr, usfInfo, &load, 1, nullptr, nullptr) > 0;
}

// A copy of a machine made small: runs of one 64-bit word (most of it is tables, mostly empty) are kept as one.
void packWords(const void* from, size_t bytes, std::vector<uint64_t>& out) {
  const auto* w = static_cast<const uint64_t*>(from);
  const size_t n = bytes / 8;
  out.clear();
  out.reserve(n / 8);
  size_t literal = SIZE_MAX;  // where the open stretch of words kept as they are has its count
  for (size_t i = 0; i < n;) {
    size_t r = 1;
    while (i + r < n && w[i + r] == w[i] && r < 0x7fffffff) ++r;
    if (r >= 3) {
      out.push_back(uint64_t(r) | 1ull << 63), out.push_back(w[i]);
      literal = SIZE_MAX, i += r;
      continue;
    }
    if (literal == SIZE_MAX) literal = out.size(), out.push_back(0);
    for (size_t k = 0; k < r; ++k) out.push_back(w[i + k]);
    out[literal] += r, i += r;
  }
  out.shrink_to_fit();
}

bool unpackWords(const std::vector<uint64_t>& from, void* to, size_t bytes) {
  auto* w = static_cast<uint64_t*>(to);
  const size_t n = bytes / 8;
  size_t at = 0;
  for (size_t i = 0; i < from.size();) {
    const uint64_t head = from[i++];
    const size_t count = size_t(head & 0x7fffffff);
    if (at + count > n) return false;
    if (head >> 63) {
      if (i >= from.size()) return false;
      std::fill(w + at, w + at + count, from[i++]);
    } else {
      if (i + count > from.size()) return false;
      std::copy(from.begin() + int64_t(i), from.begin() + int64_t(i + count), w + at);
      i += count;
    }
    at += count;
  }
  return at == n;
}

class UsfPlayer : public PackPlayer {
public:
  UsfPlayer(Container& container, const Entry& entry, bool forever) {
    load_.state = std::calloc(1, usf_get_state_size() + 16);
    if (!load_.state) return;
    usf_clear(load_.state);
    if (!usfLoad(container, entry, load_, true)) return;
    usf_set_compare(load_.state, load_.compare);
    usf_set_fifo_full(load_.state, load_.full);
    usf_set_hle_audio(load_.state, 1);
    play_ = forever ? -1 : (load_.length > 0 ? load_.length + load_.fade : 150000) * kRate / 1000;
    fade_ = std::max<int64_t>(1, load_.fade * kRate / 1000);
    good_ = true;
    // Started, with nothing heard yet (its first sounds wait in the machine): the first place kept.
    if (!usf_render_resampled(load_.state, nullptr, 0, kRate)) keep();
  }
  ~UsfPlayer() override {
    kept_.clear();
    if (load_.state) usf_shutdown(load_.state);
    std::free(load_.state);
  }
  bool good() const { return good_; }
  int rate() const override { return kRate; }
  int render(int16_t* stereo, int frames) override {
    if (play_ >= 0) frames = int(std::min<int64_t>(frames, play_ - at_));
    if (frames <= 0) return 0;
    if (const char* error = usf_render_resampled(load_.state, stereo, size_t(frames), kRate)) {
      (void)error;  // a song the engine gives up on (one that never makes a sound): it ends here
      return 0;
    }
    if (play_ >= 0 && at_ + frames > play_ - fade_) {
      for (int i = 0; i < frames; ++i) {
        const double left = std::clamp(double(play_ - at_ - i) / double(fade_), 0.0, 1.0);
        stereo[i * 2] = int16_t(stereo[i * 2] * left), stereo[i * 2 + 1] = int16_t(stereo[i * 2 + 1] * left);
      }
    }
    at_ += frames;
    keepNow();
    return frames;
  }
  // From the last place kept before it (one every five seconds played), not from the start: a whole Nintendo 64
  // played over again takes the phone several seconds a minute.
  void seek(int64_t sample) override {
    sample = std::max<int64_t>(0, sample);
    const Kept* best = nullptr;
    for (const auto& k : kept_) if (k->at <= sample && (!best || k->at > best->at)) best = k.get();
    if (best && (sample < at_ || best->at > at_)) {
      if (!putBack(*best)) kept_.clear(), best = nullptr;
    }
    if (!best && sample < at_) usf_restart(load_.state), at_ = 0;
    std::vector<int16_t> skipped(2 * 4096);
    while (at_ < sample) {
      const int frames = int(std::min<int64_t>(4096, sample - at_));
      if (usf_render_resampled(load_.state, skipped.data(), size_t(frames), kRate)) return;
      at_ += frames;
      keepNow();
    }
  }
  int64_t position() const override { return at_; }
  int64_t length() const override { return play_; }
  void keepPlaces(bool on) override {
    keeping_ = on;
    if (on) keep();
    else kept_.clear(), bytes_ = 0, every_ = kEvery;
  }

private:
  static constexpr int64_t kEvery = 5 * kRate;
  static constexpr size_t kMostBytes = size_t(96) << 20;  // (each about 0.3 MB in Donkey Kong 64's set; at most the console's 21 MB)
  struct Kept {
    int64_t at = 0;
    unsigned pc = 0;
    std::vector<uint64_t> part[2];
    void* resampler = nullptr;
    ~Kept() { usf_resampler_free(resampler); }
    size_t bytes() const { return (part[0].size() + part[1].size()) * 8; }
  };
  void keepNow() {
    if (keeping_ && !kept_.empty() && at_ >= kept_.back()->at + every_) keep();
  }
  void keep() {
    if (!usf_machine_ready(load_.state)) return;
    auto k = std::make_unique<Kept>();
    k->at = at_, k->pc = usf_machine_pc(load_.state);
    for (int i = 0; i < 2; ++i) {
      void* at = nullptr;
      const size_t n = usf_machine_part(load_.state, i, &at);
      if (n % 8) return;
      packWords(at, n, k->part[i]);
    }
    k->resampler = usf_resampler_copy(load_.state);
    if (!k->resampler) return;
    bytes_ += k->bytes();
    kept_.push_back(std::move(k));
    // Too many: every other one goes (the first stays), and they are made half as often.
    while (bytes_ > kMostBytes && kept_.size() > 2) {
      std::vector<std::unique_ptr<Kept>> fewer;
      for (size_t i = 0; i < kept_.size(); ++i) {
        if (i % 2 == 0 || i + 1 == kept_.size()) fewer.push_back(std::move(kept_[i]));
        else bytes_ -= kept_[i]->bytes();
      }
      kept_ = std::move(fewer), every_ *= 2;
    }
  }
  bool putBack(const Kept& k) {
    for (int i = 0; i < 2; ++i) {
      void* at = nullptr;
      const size_t n = usf_machine_part(load_.state, i, &at);
      if (!unpackWords(k.part[i], at, n)) return false;
    }
    usf_machine_put_back(load_.state, k.pc, k.resampler);
    at_ = k.at;
    return true;
  }
  UsfLoad load_;
  int64_t play_ = -1, fade_ = 1, at_ = 0, every_ = kEvery;
  size_t bytes_ = 0;
  std::vector<std::unique_ptr<Kept>> kept_;
  bool good_ = false, keeping_ = true;
};


// A Game Boy Advance game that plays one of its songs itself.
// An Amiga's: written down in a form of its own (it has the same ending as the other computers' songs).
class PaulaPlayer : public PackPlayer {
public:
  PaulaPlayer(std::vector<uint8_t> bytes, bool forever) : song_(PaulaSong::open(std::move(bytes))) {
    if (!song_) return;
    const double loop = song_->loop() >= 0 ? song_->seconds() - song_->loop() : 0;
    play_ = forever && loop > 0 ? -1 : int64_t((song_->seconds() + loop + (loop > 0 ? kFade : 0)) * kRate);
    fade_ = loop > 0 ? int64_t(kFade) * kRate : 1;
  }
  static bool is(Container& container, const Entry& entry, std::vector<uint8_t>& bytes) { return bytesOf(container, entry, bytes) && PaulaSong::is(bytes.data(), bytes.size()); }
  bool good() const { return song_ != nullptr; }
  void info(PackSong& song) const {
    song.samples = int64_t(song_->seconds() * kRate);
    if (song_->loop() >= 0) song.loopStart = int64_t(song_->loop() * kRate), song.loopEnd = song.samples;
    song.play = play_;
  }
  int rate() const override { return kRate; }
  int render(int16_t* stereo, int frames) override {
    if (play_ >= 0) frames = int(std::min<int64_t>(frames, play_ - at_));
    if (frames <= 0) return 0;
    song_->render(stereo, frames);
    for (int i = 0; play_ >= 0 && fade_ > 1 && i < frames; ++i) {
      if (at_ + i <= play_ - fade_) continue;
      const double left = std::clamp(double(play_ - at_ - i) / double(fade_), 0.0, 1.0);
      stereo[i * 2] = int16_t(stereo[i * 2] * left), stereo[i * 2 + 1] = int16_t(stereo[i * 2 + 1] * left);
    }
    at_ += frames;
    return frames;
  }
  void seek(int64_t sample) override {
    sample = std::max<int64_t>(0, sample);
    if (sample < at_) song_->restart(), at_ = 0;
    while (at_ < sample) {
      const int n = int(std::min<int64_t>(1 << 20, sample - at_));
      song_->render(nullptr, n), at_ += n;
    }
  }
  int64_t position() const override { return at_; }
  int64_t length() const override { return play_; }

private:
  std::unique_ptr<PaulaSong> song_;
  int64_t play_ = -1, fade_ = 1, at_ = 0;
};
class GbaPlayer : public PackPlayer {
public:
  GbaPlayer(Container& container, const Entry& entry, bool forever) : song_(openGbaSong(container.open(entry))) {
    if (!song_) return;
    GbaMachine& m = song_->machine;
    m.out.clear(), m.listen = true;
    keep();
    const double loop = song_->loop >= 0 ? song_->seconds - song_->loop : 0;
    play_ = forever ? -1 : int64_t((song_->seconds + loop + (loop > 0 ? kFade : 0)) * GbaMachine::kRate);
    fade_ = loop > 0 ? int64_t(kFade) * GbaMachine::kRate : 1;
  }
  void keepPlaces(bool on) override { keeping_ = on; }
  bool good() const { return song_ != nullptr; }
  int rate() const override { return GbaMachine::kRate; }
  int render(int16_t* stereo, int frames) override {
    if (play_ >= 0) frames = int(std::min<int64_t>(frames, play_ - at_));
    if (frames <= 0) return 0;
    frames = take(stereo, frames);
    if (play_ >= 0 && at_ > play_ - fade_ && fade_ > 1) {
      for (int i = 0; i < frames; ++i) {
        const double left = std::clamp(double(play_ - (at_ - frames) - i) / double(fade_), 0.0, 1.0);
        stereo[i * 2] = int16_t(stereo[i * 2] * left), stereo[i * 2 + 1] = int16_t(stereo[i * 2 + 1] * left);
      }
    }
    return frames;
  }
  void seek(int64_t sample) override {
    sample = std::max<int64_t>(0, sample);
    // (From the last place before it that was kept, one every twenty seconds.)
    const Kept* best = nullptr;
    for (const Kept& k : kept_) if (k.at <= sample && (!best || k.at > best->at)) best = &k;
    if (best && (sample < at_ || best->at > at_)) {
      std::vector<uint8_t> state(best->bytes + 7 & ~size_t(7));
      if (!unpackWords(best->state, state.data(), state.size())) return;
      state.resize(best->bytes);
      song_->machine.back(state), song_->machine.out.clear(), used_ = 0, at_ = best->at;
    }
    std::vector<int16_t> skipped(2 * 4096);
    while (at_ < sample && take(skipped.data(), int(std::min<int64_t>(4096, sample - at_))) > 0) {}
  }
  int64_t position() const override { return at_; }

private:
  struct Kept { int64_t at; size_t bytes; std::vector<uint64_t> state; };
  void keep() {
    std::vector<uint8_t> state;
    song_->machine.keep(state);
    Kept k{at_, state.size(), {}};
    state.resize(state.size() + 7 & ~size_t(7));
    packWords(state.data(), state.size(), k.state);
    kept_.push_back(std::move(k));
  }
  int take(int16_t* stereo, int frames) {
    GbaMachine& m = song_->machine;
    int done = 0;
    while (done < frames) {
      const size_t there = (m.out.size() - used_) / 2;
      if (!there) {
        m.out.clear(), used_ = 0;
        if (m.lost()) break;
        if (keeping_ && at_ >= kept_.back().at + 20 * GbaMachine::kRate && kept_.size() < 40) keep();
        m.run(m.clock() + GbaMachine::kFrame * 2);
        if (m.out.empty()) break;
        continue;
      }
      const int n = int(std::min<size_t>(there, size_t(frames - done)));
      std::memcpy(stereo + done * 2, m.out.data() + used_, size_t(n) * 4);
      used_ += size_t(n) * 2, done += n, at_ += n;
    }
    return done;
  }
  std::unique_ptr<GbaSongPlayer> song_;
  std::vector<Kept> kept_;
  bool keeping_ = true;
  size_t used_ = 0;
  int64_t play_ = -1, fade_ = 1, at_ = 0;
};

// Nobody looks at the app: songs are then made only a little ahead (setUnseen in packs.h).
std::atomic<bool> gUnseen{false};
// The page with the song's bar is open: all of the song is wanted, for jumping about in it.
std::atomic<bool> gBar{false};

// The thread that calls: in a hurry on any core, else modestly and off the fastest ones, which use the most power.
void hurry(bool on) {
#ifdef __linux__
  static const cpu_set_t modest = [] {
    cpu_set_t set;
    CPU_ZERO(&set);
    long most = 0;
    std::vector<long> speeds;
    for (int i = 0; i < 64; ++i) {
      std::ifstream in("/sys/devices/system/cpu/cpu" + std::to_string(i) + "/cpufreq/cpuinfo_max_freq");
      long speed = 0;
      if (!(in >> speed)) break;
      speeds.push_back(speed), most = std::max(most, speed);
    }
    int n = 0;
    for (size_t i = 0; i < speeds.size(); ++i) {
      if (speeds[i] == most) continue;
      CPU_SET(int(i), &set);
      ++n;
    }
    for (int i = 0; n < 2 && i < 64; ++i) {
      CPU_SET(i, &set);
    }
    return set;
  }();
  setpriority(PRIO_PROCESS, 0, on ? -8 : 10);
  cpu_set_t all;
  CPU_ZERO(&all);
  for (int i = 0; i < 64; ++i) {
    CPU_SET(i, &all);
  }
  sched_setaffinity(0, sizeof all, on ? &all : &modest);
#else
  (void)on;
#endif
}

// See playAhead in packs.h.
class AheadPlayer : public PackPlayer {
public:
  explicit AheadPlayer(std::unique_ptr<PackPlayer> inner) : inner_(std::move(inner)), rate_(inner_->rate()) {
    inner_->keepPlaces(false);  // (its sound is kept: it only ever goes on)
    worker_ = std::thread([this] {
      try {
        run();
      } catch (...) {
        // (No memory left, most likely: the song ends where it is.)
        std::lock_guard<std::mutex> hold(mutex_);
        ended_ = true;
        changed_.notify_all();
      }
    });
  }
  ~AheadPlayer() override {
    {
      std::lock_guard<std::mutex> hold(mutex_);
      quit_ = true;
    }
    changed_.notify_all();
    if (worker_.joinable()) worker_.join();
  }
  int rate() const override { return rate_; }
  int64_t length() const override { return inner_->length(); }
  int render(int16_t* stereo, int frames) override {
    std::unique_lock<std::mutex> hold(mutex_);
    // (Past what is kept, the worker stopped there: on as the song goes, straight from the player.)
    if (full_ && read_ >= made_) {
      if (innerAt_ != read_) inner_->seek(read_), innerAt_ = read_;
      const int n = inner_->render(stereo, frames);
      if (n > 0) read_ += n, innerAt_ += n;
      return n;
    }
    if (!(made_ > read_ || ended_ || full_ || quit_)) {
      waiting_ = true;
      changed_.notify_all();
      changed_.wait(hold, [&] { return made_ > read_ || ended_ || full_ || quit_; });
      waiting_ = false;
    }
    if (full_ && read_ >= made_) {
      hold.unlock();
      return render(stereo, frames);
    }
    const int64_t n = std::min<int64_t>(frames, made_ - read_);
    if (n <= 0) return 0;
    for (int64_t done = 0; done < n;) {
      const int64_t at = read_ + done, c = at / kChunk, off = at % kChunk, take = std::min(n - done, kChunk - off);
      std::memcpy(stereo + done * 2, chunks_[size_t(c)].get() + off * 2, size_t(take) * 4);
      done += take;
    }
    read_ += n, listened_ += n;
    if (resting_ && made_ - read_ < kLeast * rate_) changed_.notify_all();
    return int(n);
  }
  bool ready(int ms) override {
    std::unique_lock<std::mutex> hold(mutex_);
    auto there = [&] { return made_ > read_ || ended_ || full_ || quit_; };
    if (there()) return true;
    changed_.notify_all();
    return changed_.wait_for(hold, std::chrono::milliseconds(ms), there);
  }
  void seek(int64_t sample) override {
    std::lock_guard<std::mutex> hold(mutex_);
    read_ = std::max<int64_t>(0, sample);
    if (ended_) read_ = std::min(read_, made_);
    changed_.notify_all();
  }
  int64_t position() const override {
    std::lock_guard<std::mutex> hold(mutex_);
    return read_;
  }

private:
  static constexpr int64_t kChunk = 1 << 16;  // frames
  // Seconds ahead: made up to kMost, then a rest until only kLeast are left. All of the song is made (for jumping about in
  // it) when the page with its bar is open, or once it has been listened to for a while with the app in sight: many songs
  // are skipped after a moment.
  static constexpr int64_t kMost = 30, kLeast = 14, kSettled = 20;
  void run() {
    const int64_t most = int64_t(rate_) * 600;
    std::vector<int16_t> block(2 * 4096);
    bool hurried = true;
    for (;;) {
      bool now = false;
      {
        std::unique_lock<std::mutex> hold(mutex_);
        for (;;) {
          if (quit_) return;
          // (The first seconds, and whatever is waited for, as fast as it goes.)
          now = waiting_ || made_ - read_ < 3 * rate_;
          if (now || (!gUnseen && (gBar || listened_ > kSettled * rate_)) || made_ - read_ < (resting_ ? kLeast : kMost) * rate_) break;
          resting_ = true;
          changed_.wait_for(hold, std::chrono::milliseconds(std::clamp<int64_t>((made_ - read_) * 1000 / rate_ - kLeast * 1000, 250, 10000)));
        }
        resting_ = false;
        if (made_ >= most) {
          inner_->keepPlaces(true);
          full_ = true, innerAt_ = made_;
          changed_.notify_all();
          return;
        }
      }
      if (now != hurried) hurry(now), hurried = now;
      const int n = inner_->render(block.data(), 4096);
      std::lock_guard<std::mutex> hold(mutex_);
      if (n <= 0) {
        ended_ = true;
        changed_.notify_all();
        return;
      }
      for (int i = 0; i < n;) {
        const int64_t c = made_ / kChunk, off = made_ % kChunk, take = std::min<int64_t>(n - i, kChunk - off);
        if (size_t(c) >= chunks_.size()) chunks_.push_back(std::make_unique<int16_t[]>(size_t(kChunk) * 2));
        std::memcpy(chunks_[size_t(c)].get() + off * 2, block.data() + i * 2, size_t(take) * 4);
        i += int(take), made_ += take;
      }
      changed_.notify_all();
    }
  }
  std::unique_ptr<PackPlayer> inner_;
  const int rate_;
  mutable std::mutex mutex_;
  std::condition_variable changed_;
  std::vector<std::unique_ptr<int16_t[]>> chunks_;
  int64_t made_ = 0, read_ = 0, innerAt_ = 0, listened_ = 0;
  bool ended_ = false, full_ = false, quit_ = false, waiting_ = false, resting_ = false;
  std::thread worker_;
};

} // namespace

void setUnseen(bool on) { gUnseen = on; }
void setBar(bool on) { gBar = on; }

std::unique_ptr<PackPlayer> playAhead(std::unique_ptr<PackPlayer> player) {
  if (!player) return player;
  return std::make_unique<AheadPlayer>(std::move(player));
}

bool packFile(const std::string& path) {
  const std::string kind = extensionOf(path);
  return gmeFile(kind) || vgmFile(kind) || usfFile(kind) || psfFile(kind) || gbaFile(kind);
}

bool musicFile(const std::string& path) {
  return oneOf(extensionOf(path), {"mp3", "flac", "ogg", "m4a", "opus", "wma", "aac", "wav", "aif", "aiff", "ape", "wv", "tak", "mpc"});
}

bool packCostly(const std::string& path) {
  const std::string kind = extensionOf(path);
  return usfFile(kind) || psfFile(kind) || gbaFile(kind);
}

std::vector<PackSong> packSongs(Container& container, const Entry& entry) {
  std::vector<PackSong> songs;
  const std::string kind = extensionOf(entry.path);
  if (gmeFile(kind)) {
    gmeSongs(container, entry, songs);
  } else if (std::vector<uint8_t> bytes; kind == "vgm" && PaulaPlayer::is(container, entry, bytes)) {
    PaulaPlayer player(std::move(bytes), false);
    if (player.good()) {
      songs.emplace_back();
      player.info(songs.back());
    }
  } else if (vgmFile(kind)) {
    ChipPlayer player(container, entry, false);
    if (player.good()) {
      songs.emplace_back();
      player.info(songs.back());
    }
  } else if (usfFile(kind)) {
    UsfLoad load;
    if (usfLoad(container, entry, load, false)) {
      load.song.samples = (load.length > 0 ? load.length : 150000) * kRate / 1000;
      load.song.play = load.song.samples + load.fade * kRate / 1000;
      songs.push_back(std::move(load.song));
    }
  }
  for (PackSong& song : songs) song.rate = kRate;
  return songs;
}

std::unique_ptr<PackPlayer> openPack(Container& container, const Entry& entry, int song, bool loopForever) {
  const std::string kind = extensionOf(entry.path);
  if (gmeFile(kind)) {
    Music_Emu* emu = GmePlayer::load(container, entry);
    if (!emu) return nullptr;
    gme_info_t* info = nullptr;
    int64_t ms = 150000;
    int fade = kFade;
    if (!gme_track_info(emu, &info, song) && info) {
      if (info->play_length > 0) ms = info->play_length;
      if (!loopForever && lengthless(kind, info)) {
        const ChipLength length = chipLengthOf(container, entry, emu, song);
        if (length.known) ms = int64_t((length.intro + length.loop * 2) * 1000), fade = length.loop > 0 ? kFade : 0;
      }
      gme_free_info(info);
    }
    auto player = std::make_unique<GmePlayer>(emu, song, ms * kRate / 1000 + int64_t(fade) * kRate, fade, loopForever);
    return player->good() ? std::move(player) : nullptr;
  }
  if (std::vector<uint8_t> bytes; kind == "vgm" && PaulaPlayer::is(container, entry, bytes)) {
    auto player = std::make_unique<PaulaPlayer>(std::move(bytes), loopForever);
    return player->good() ? std::move(player) : nullptr;
  }
  if (vgmFile(kind)) {
    auto player = std::make_unique<ChipPlayer>(container, entry, loopForever);
    return player->good() ? std::move(player) : nullptr;
  }
  if (usfFile(kind)) {
    auto player = std::make_unique<UsfPlayer>(container, entry, loopForever);
    return player->good() ? std::move(player) : nullptr;
  }
  if (gbaFile(kind)) {
    auto player = std::make_unique<GbaPlayer>(container, entry, loopForever);
    return player->good() ? std::move(player) : nullptr;
  }
  return nullptr;
}

} // namespace gamemusic
