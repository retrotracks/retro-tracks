// Discs made of tracks: CD audio as music, and the files of the data track.
#include "readers.h"

#include <algorithm>
#include <cstring>
#include <sstream>

namespace gamemusic {

namespace {

// A RIFF header ahead of raw CD audio, so a track reads as a plain WAV. (From emufii's CHD reader.)
class WavSource : public Source {
public:
  explicit WavSource(std::shared_ptr<Source> pcm) : pcm_(std::move(pcm)) {
    const uint32_t bytes = uint32_t(pcm_->size() & ~int64_t(3));
    std::memcpy(header_, "RIFF", 4);
    put32(header_ + 4, 36 + bytes);
    std::memcpy(header_ + 8, "WAVEfmt ", 8);
    put32(header_ + 16, 16);
    put16(header_ + 20, 1);
    put16(header_ + 22, 2);
    put32(header_ + 24, 44100);
    put32(header_ + 28, 44100 * 4);
    put16(header_ + 32, 4);
    put16(header_ + 34, 16);
    std::memcpy(header_ + 36, "data", 4);
    put32(header_ + 40, bytes);
    size_ = 44 + int64_t(bytes);
  }
  int64_t size() const override { return size_; }
  bool read(int64_t offset, void* destination, size_t length) override {
    if (!liesIn(offset, length, size_)) return false;
    auto* out = static_cast<uint8_t*>(destination);
    if (offset < 44) {
      const size_t take = size_t(std::min<int64_t>(int64_t(length), 44 - offset));
      std::memcpy(out, header_ + offset, take);
      out += take;
      offset += int64_t(take);
      length -= take;
    }
    return length == 0 || pcm_->read(offset - 44, out, length);
  }

private:
  static void put16(uint8_t* p, uint16_t v) { p[0] = uint8_t(v), p[1] = uint8_t(v >> 8); }
  static void put32(uint8_t* p, uint32_t v) { put16(p, uint16_t(v)), put16(p + 2, uint16_t(v >> 16)); }
  std::shared_ptr<Source> pcm_;
  uint8_t header_[44];
  int64_t size_;
};

// A Dreamcast disc's files lie from sector 45000 on and name their places counted from the disc's start.
class GdromSource : public Source {
public:
  explicit GdromSource(std::vector<DiscTrack> tracks) : tracks_(std::move(tracks)) {
    for (const DiscTrack& t : tracks_) end_ = std::max(end_, t.lba + t.bytes->size() / t.sector);
  }
  int64_t size() const override { return end_ * 2048; }
  bool read(int64_t offset, void* destination, size_t length) override {
    auto* out = static_cast<uint8_t*>(destination);
    while (length > 0) {
      int64_t lba = offset / 2048;
      const size_t within = size_t(offset % 2048), take = std::min<size_t>(length, 2048 - within);
      if (lba < 45000) lba += 45000;
      const DiscTrack* on = nullptr;
      for (const DiscTrack& t : tracks_) if (!t.audio && lba >= t.lba && lba < t.lba + t.bytes->size() / t.sector) on = &t;
      if (!on || !on->bytes->read((lba - on->lba) * on->sector + (on->sector == 2352 ? 16 : 0) + int64_t(within), out, take)) return false;
      out += take;
      offset += int64_t(take);
      length -= take;
    }
    return true;
  }

private:
  std::vector<DiscTrack> tracks_;
  int64_t end_ = 0;
};

// A Dreamcast disc copied to a CD-R: its files lie in the last track and name their places counted from the disc's start.
// (What a sector holds besides them depends on its kind: see DiscJuggler below.)
class CdrSource : public Source {
public:
  CdrSource(std::shared_ptr<Source> bytes, int64_t lba, int sector, int ahead) : bytes_(std::move(bytes)), lba_(lba), sector_(sector), ahead_(ahead) {}
  int64_t size() const override { return (lba_ + bytes_->size() / sector_) * 2048; }
  bool read(int64_t offset, void* destination, size_t length) override {
    if (!liesIn(offset, length, size())) return false;
    auto* out = static_cast<uint8_t*>(destination);
    while (length > 0) {
      const int64_t lba = offset / 2048, in = lba < lba_ ? lba : lba - lba_;
      const size_t within = size_t(offset % 2048), take = std::min<size_t>(length, 2048 - within);
      if (!bytes_->read(in * sector_ + ahead_ + int64_t(within), out, take)) return false;
      out += take, offset += int64_t(take), length -= take;
    }
    return true;
  }

private:
  std::shared_ptr<Source> bytes_;
  int64_t lba_;
  int sector_, ahead_;
};

class TrackContainer : public Container {
public:
  explicit TrackContainer(const char* format) : format_(format) {}
  const char* format() const override { return format_; }
  const std::vector<Entry>& files() const override { return files_; }
  std::shared_ptr<Source> open(const Entry& entry) override {
    const auto track = audio_.find(entry.path);
    if (track != audio_.end()) return track->second;
    return data_ ? data_->open(entry) : nullptr;
  }
  std::shared_ptr<Source> image() override { return data_ ? data_->image() : nullptr; }

  const char* format_;
  std::unique_ptr<Container> data_;
  std::map<std::string, std::shared_ptr<Source>> audio_;
  std::vector<Entry> files_;
};

std::string folderOf(const std::string& path) {
  const size_t slash = path.find_last_of('/');
  return slash == std::string::npos ? "" : path.substr(0, slash + 1);
}

std::unique_ptr<Container> cueDisc(const std::string& text, const TrackFiles& fileNamed) {
  std::istringstream in(text);
  struct Part {
    DiscTrack track;
    std::shared_ptr<Source> file;
    int64_t start = -1;  // frames into its file
    std::string wave;
  };
  std::vector<Part> parts;
  std::shared_ptr<Source> file;
  std::string line, wave;
  while (std::getline(in, line)) {
    std::istringstream words(line);
    std::string word;
    words >> word;
    for (char& c : word) c = char(std::toupper(static_cast<unsigned char>(c)));
    if (word == "FILE") {
      const size_t a = line.find('"'), b = line.rfind('"');
      std::string name;
      if (a != std::string::npos && b > a) name = line.substr(a + 1, b - a - 1);
      else words >> name;
      std::replace(name.begin(), name.end(), '\\', '/');
      file = fileNamed(name);
      if (!file) return nullptr;
      wave = extensionOf(name) == "bin" || extensionOf(name) == "img" || extensionOf(name) == "iso" ? "" : extensionOf(name);
    } else if (word == "TRACK" && file) {
      Part p;
      std::string mode;
      words >> p.track.number >> mode;
      for (char& c : mode) c = char(std::toupper(static_cast<unsigned char>(c)));
      p.track.audio = mode == "AUDIO";
      const size_t slash = mode.find('/');
      p.track.sector = p.track.audio || slash == std::string::npos ? 2352 : std::atoi(mode.c_str() + slash + 1);
      p.file = file;
      p.wave = wave;
      if (p.track.sector < 2048 || p.track.sector > 2448) return nullptr;
      parts.push_back(std::move(p));
    } else if (word == "INDEX" && !parts.empty()) {
      int number = 0, m = 0, s = 0, f = 0;
      char colon;
      words >> number >> m >> colon >> s >> colon >> f;
      if (number == 1 || parts.back().start < 0) parts.back().start = (int64_t(m) * 60 + s) * 75 + f;
    }
  }
  std::vector<DiscTrack> tracks;
  for (size_t i = 0; i < parts.size(); ++i) {
    Part& p = parts[i];
    if (p.start < 0) p.start = 0;
    // Within one file the sectors of an earlier track may be of another size; that is rare enough to leave out.
    const int64_t start = p.start * p.track.sector;
    int64_t stop = p.file->size();
    if (i + 1 < parts.size() && parts[i + 1].file == p.file) stop = std::min(stop, parts[i + 1].start * p.track.sector);
    if (!p.wave.empty() && p.wave != "raw") continue;  // the track is a sound file of its own next to the sheet
    p.track.bytes = slice(p.file, start, stop - start);
    if (p.track.bytes && p.track.bytes->size() > 0) tracks.push_back(std::move(p.track));
  }
  return tracks.empty() ? nullptr : openTracks("Disc", std::move(tracks), false);
}

std::unique_ptr<Container> gdiDisc(const std::string& text, const TrackFiles& fileNamed) {
  std::istringstream in(text);
  int count = 0;
  if (!(in >> count) || count < 3 || count > 99) return nullptr;
  std::vector<DiscTrack> tracks;
  std::string line;
  std::getline(in, line);
  while (std::getline(in, line)) {
    std::istringstream words(line);
    DiscTrack t;
    int type = 0;
    if (!(words >> t.number >> t.lba >> type >> t.sector)) continue;
    std::string name;
    const size_t a = line.find('"'), b = line.rfind('"');
    if (a != std::string::npos && b > a) name = line.substr(a + 1, b - a - 1);
    else words >> name;
    t.audio = type == 0;
    if (t.sector != 2352 && t.sector != 2048) return nullptr;
    t.bytes = fileNamed(name);
    if (!t.bytes) return nullptr;
    tracks.push_back(std::move(t));
  }
  return tracks.empty() ? nullptr : openTracks("Disc", std::move(tracks), true);
}

} // namespace

std::unique_ptr<Container> openTracks(const char* format, std::vector<DiscTrack> tracks, bool gdrom) {
  auto disc = std::make_unique<TrackContainer>(format);
  for (const DiscTrack& t : tracks) {
    if (t.audio) {
      // The first part of a Dreamcast disc only holds the spoken "this is not a music CD" warning.
      if (gdrom && t.lba < 45000) continue;
      char name[32];
      std::snprintf(name, sizeof name, "CD-DA/Track %02d.wav", t.number);
      auto wav = std::make_shared<WavSource>(t.bytes);
      disc->audio_[name] = wav;
      disc->files_.push_back({name, 0, wav->size()});
    } else if (!gdrom && !disc->data_) {
      disc->data_ = openIso9660(t.bytes);
      if (!disc->data_) disc->data_ = openOpera(t.bytes);
      if (!disc->data_) disc->data_ = openCdi(t.bytes);
    }
  }
  if (gdrom) disc->data_ = openIso9660(std::make_shared<GdromSource>(std::move(tracks)));
  // A CD-i disc says so: any file on it may hold sound sectors (see xaIndex).
  if (disc->data_ && std::strcmp(disc->data_->format(), "CD-i") == 0) disc->format_ = "CD-i";
  if (disc->data_) for (const Entry& entry : disc->data_->files()) disc->files_.push_back(entry);
  if (disc->files_.empty()) return nullptr;
  return disc;
}

// DiscJuggler's .cdi: the tracks one after the other from the file's start, then the list of them; the last eight bytes say
// which edition wrote it and where the list begins (in the newest one counted from the end).
std::unique_ptr<Container> openDiscJuggler(std::shared_ptr<Source> image) {
  uint8_t tail[8];
  if (!image || image->size() < 4096 || !image->read(image->size() - 8, tail, 8)) return nullptr;
  const uint32_t edition = le32(tail), said = le32(tail + 4);
  if (edition < 0x80000004 || edition > 0x80000006 || !said || said >= image->size()) return nullptr;
  const int64_t from = edition == 0x80000006 ? image->size() - int64_t(said) : int64_t(said);
  std::vector<uint8_t> list(size_t(std::min<int64_t>(image->size() - from, 1 << 20)));
  if (!image->read(from, list.data(), list.size())) return nullptr;
  size_t p = 0;
  bool whole = true;
  const auto word = [&](size_t bytes) {
    uint32_t v = 0;
    if (p + bytes > list.size()) { whole = false; return v; }
    for (size_t i = 0; i < bytes; ++i) v |= uint32_t(list[p + i]) << (8 * i);
    p += bytes;
    return v;
  };
  auto disc = std::make_unique<TrackContainer>("Disc");
  struct Data { std::shared_ptr<Source> bytes; int64_t lba; int sector, ahead; };
  std::vector<Data> data;
  int64_t at = 0;
  int number = 0;
  static const uint8_t kMark[10] = {0, 0, 1, 0, 0, 0, 255, 255, 255, 255};
  const uint32_t sessions = word(2);
  if (!sessions || sessions > 99) return nullptr;
  for (uint32_t s = 0; s < sessions && whole; ++s) {
    const uint32_t count = word(2);
    if (count > 99) return nullptr;
    for (uint32_t t = 0; t < count && whole; ++t) {
      if (word(4)) p += 8;  // (more is told from 3.00.780 on)
      if (p + 20 > list.size() || std::memcmp(&list[p], kMark, 10) != 0 || std::memcmp(&list[p + 10], kMark, 10) != 0) return nullptr;
      p += 24;
      p += word(1);  // its name
      p += 19;
      if (word(4) == 0x80000000) p += 8;
      p += 2;
      const int64_t gap = word(4), length = word(4);
      p += 6;
      const uint32_t mode = word(4);
      p += 12;
      const int64_t start = word(4), total = word(4);
      p += 16;
      const uint32_t kind = word(4);
      p += 29;
      if (edition != 0x80000004) {
        p += 5;
        if (word(4) == 0xFFFFFFFF) p += 78;
      }
      static const int kSizes[] = {2048, 2336, 2352, 2368, 2448};
      if (!whole || kind > 4 || mode > 2 || total < gap || at + total * kSizes[kind] > from) return nullptr;
      const int sector = kSizes[kind];
      auto bytes = slice(image, at + gap * sector, std::min(length, total - gap) * sector);
      at += total * sector;
      ++number;
      if (!bytes || bytes->size() < sector) continue;
      if (mode == 0) {
        if (sector != 2352) continue;
        char name[32];
        std::snprintf(name, sizeof name, "CD-DA/Track %02d.wav", number);
        auto wav = std::make_shared<WavSource>(bytes);
        disc->audio_[name] = wav;
        disc->files_.push_back({name, 0, wav->size()});
      } else {
        // (Ahead of the 2048 bytes: twelve to find the sector by, its place, and in the second mode eight that say what it holds.)
        data.push_back({bytes, start + gap - 150, sector, (sector >= 2352 ? 16 : 0) + (mode == 2 && sector != 2048 ? 8 : 0)});
      }
    }
    p += edition == 0x80000004 ? 12 : 13;
  }
  // (The last data track is the one that starts; on some discs it only points to the first, which has the files.)
  for (auto d = data.rbegin(); d != data.rend() && !disc->data_; ++d) {
    for (const int64_t lba : {d->lba, d->lba + 150, int64_t(0)}) {
      disc->data_ = openIso9660(std::make_shared<CdrSource>(d->bytes, std::max<int64_t>(lba, 0), d->sector, d->ahead));
      if (disc->data_ && !disc->data_->files().empty()) break;
      disc->data_.reset();
    }
  }
  if (disc->data_) for (const Entry& entry : disc->data_->files()) disc->files_.push_back(entry);
  if (disc->files_.empty()) return nullptr;
  return disc;
}

std::unique_ptr<Container> openSheet(const std::string& path) {
  auto sheet = openFile(path);
  if (!sheet || sheet->size() > (1 << 20)) return nullptr;
  std::string text(size_t(sheet->size()), '\0');
  if (!sheet->read(0, text.data(), text.size())) return nullptr;
  const std::string folder = folderOf(path);
  return openSheetText(extensionOf(path), text, [&](const std::string& name) {
    auto file = openFile(folder + name);
    return file ? file : openFile(folder + name.substr(name.find_last_of('/') + 1));
  });
}

std::unique_ptr<Container> openSheetText(const std::string& kind, const std::string& text, const TrackFiles& fileNamed) {
  if (text.size() > (1 << 20)) return nullptr;
  return kind == "gdi" ? gdiDisc(text, fileNamed) : cueDisc(text, fileNamed);
}

} // namespace gamemusic
