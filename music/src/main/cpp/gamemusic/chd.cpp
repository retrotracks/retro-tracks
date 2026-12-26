#include <libchdr/chd.h>

#include <cstdio>
#include <cstring>
#include <algorithm>
#include <mutex>

#include "internal.h"
#include "../readers/readers.h"

namespace gamemusic {

namespace {

constexpr int64_t kFrame = 2352 + 96;

struct Cursor {
  std::shared_ptr<Source> source;
  int64_t position = 0;
};

uint64_t fileSize(void* user) { return uint64_t(static_cast<Cursor*>(user)->source->size()); }
size_t fileRead(void* buffer, size_t size, size_t count, void* user) {
  auto* cursor = static_cast<Cursor*>(user);
  const int64_t wanted = int64_t(size * count);
  const int64_t take = std::min(wanted, cursor->source->size() - cursor->position);
  if (take <= 0 || !cursor->source->read(cursor->position, buffer, size_t(take))) return 0;
  cursor->position += take;
  return size_t(take) / (size ? size : 1);
}
int fileClose(void* user) {
  delete static_cast<Cursor*>(user);
  return 0;
}
int fileSeek(void* user, int64_t offset, int whence) {
  auto* cursor = static_cast<Cursor*>(user);
  const int64_t base = whence == SEEK_SET ? 0 : whence == SEEK_CUR ? cursor->position : cursor->source->size();
  cursor->position = base + offset;
  return 0;
}
const core_file_callbacks kCallbacks = {fileSize, fileRead, fileClose, fileSeek};

// The hunks, read one at a time: every byte of the disc in its stored order.
class ChdData {
public:
  explicit ChdData(chd_file* chd) : chd_(chd), hunk_(chd_get_header(chd)->hunkbytes) {}
  ~ChdData() { chd_close(chd_); }
  uint32_t hunkBytes() const { return uint32_t(hunk_.size()); }
  uint32_t hunks() const { return chd_get_header(chd_)->totalhunks; }
  bool read(int64_t offset, uint8_t* out, size_t length) {
    std::lock_guard<std::mutex> lock(mutex_);
    while (length > 0) {
      const int64_t number = offset / int64_t(hunk_.size());
      if (number >= hunks()) return false;
      if (number != cached_) {
        cached_ = -1;
        if (chd_read(chd_, uint32_t(number), hunk_.data()) != CHDERR_NONE) return false;
        cached_ = number;
      }
      const int64_t within = offset % int64_t(hunk_.size());
      const size_t take = size_t(std::min<int64_t>(int64_t(length), int64_t(hunk_.size()) - within));
      std::memcpy(out, hunk_.data() + within, take);
      out += take;
      offset += int64_t(take);
      length -= take;
    }
    return true;
  }

private:
  chd_file* chd_;
  std::vector<uint8_t> hunk_;
  std::mutex mutex_;
  int64_t cached_ = -1;
};

// One track's 2352-byte sectors, the subcode left out; audio comes back little-endian as CD-DA plays.
class TrackSource : public Source {
public:
  TrackSource(std::shared_ptr<ChdData> data, int64_t firstFrame, int64_t frames, bool audio, int sector)
      : data_(std::move(data)), first_(firstFrame), frames_(frames), audio_(audio), sector_(sector) {}
  int64_t size() const override { return frames_ * sector_; }
  bool read(int64_t offset, void* destination, size_t length) override {
    if (!liesIn(offset, length, size())) return false;
    auto* out = static_cast<uint8_t*>(destination);
    while (length > 0) {
      const int64_t frame = offset / sector_;
      const int64_t within = offset % sector_;
      const size_t take = size_t(std::min<int64_t>(int64_t(length), sector_ - within));
      if (!data_->read((first_ + frame) * kFrame + within, out, take)) return false;
      if (audio_) {
        // CHD keeps CD-DA big-endian; a sample's two bytes always fall on the same side of a frame.
        for (size_t i = (within & 1) ? 1 : 0; i + 1 < take; i += 2) std::swap(out[i], out[i + 1]);
      }
      out += take;
      offset += int64_t(take);
      length -= take;
    }
    return true;
  }

private:
  std::shared_ptr<ChdData> data_;
  int64_t first_, frames_;
  bool audio_;
  int sector_;
};

} // namespace

std::unique_ptr<Container> openChd(const std::shared_ptr<Source>& image) {
  uint8_t magic[8];
  if (image->size() < 124 || !image->read(0, magic, 8) || std::memcmp(magic, "MComprHD", 8) != 0) return nullptr;
  chd_file* chd = nullptr;
  if (chd_open_core_file_callbacks(&kCallbacks, new Cursor{image, 0}, CHD_OPEN_READ, nullptr, &chd) != CHDERR_NONE) {
    return nullptr;
  }
  auto data = std::make_shared<ChdData>(chd);
  char meta[256];
  uint32_t length = 0;
  // A DVD (PS2, PSP) is plain 2048-byte sectors, hunk after hunk.
  class Flat : public Source {
  public:
    explicit Flat(std::shared_ptr<ChdData> d) : d_(std::move(d)) {}
    int64_t size() const override { return int64_t(d_->hunks()) * d_->hunkBytes(); }
    bool read(int64_t offset, void* out, size_t n) override {
      return liesIn(offset, n, size()) && d_->read(offset, static_cast<uint8_t*>(out), n);
    }

  private:
    std::shared_ptr<ChdData> d_;
  };
  std::vector<DiscTrack> tracks;
  bool gdrom = false;
  int64_t frame = 0, lba = 0;
  for (uint32_t index = 0; index < 99; ++index) {
    int track = 0, frames = 0, pad = 0, pregap = 0, postgap = 0;
    char type[32] = {}, subtype[32] = {}, pgtype[32] = {}, pgsub[32] = {};
    auto tag = [&](uint32_t which) {
      if (chd_get_metadata(chd, which, index, meta, sizeof meta, &length, nullptr, nullptr) != CHDERR_NONE) return false;
      meta[std::min<size_t>(length, sizeof meta - 1)] = 0;
      return true;
    };
    // (libchdr's own formats set no limit to the words.)
    if (tag(CDROM_TRACK_METADATA2_TAG)) {
      if (std::sscanf(meta, "TRACK:%d TYPE:%31s SUBTYPE:%31s FRAMES:%d PREGAP:%d PGTYPE:%31s PGSUB:%31s POSTGAP:%d", &track, type, subtype, &frames, &pregap, pgtype, pgsub, &postgap) < 4) break;
    } else if (tag(CDROM_TRACK_METADATA_TAG)) {
      if (std::sscanf(meta, "TRACK:%d TYPE:%31s SUBTYPE:%31s FRAMES:%d", &track, type, subtype, &frames) < 4) break;
    } else if (tag(GDROM_TRACK_METADATA_TAG)) {
      if (std::sscanf(meta, "TRACK:%d TYPE:%31s SUBTYPE:%31s FRAMES:%d PAD:%d PREGAP:%d PGTYPE:%31s PGSUB:%31s POSTGAP:%d", &track, type, subtype, &frames, &pad, &pregap, pgtype, pgsub, &postgap) < 5) break;
      gdrom = true;
    } else {
      break;
    }
    if (frames <= 0 || frames > 10000000 || pad < 0) break;
    const bool audio = std::strcmp(type, "AUDIO") == 0;
    const bool cooked = std::strcmp(type, "MODE1") == 0 || std::strcmp(type, "MODE2_FORM1") == 0;
    DiscTrack t;
    t.number = track;
    t.audio = audio;
    t.sector = cooked ? 2048 : 2352;
    t.lba = lba;
    t.bytes = std::make_shared<TrackSource>(data, frame, std::max(0, frames - pad), audio, t.sector);
    if (frames > pad) tracks.push_back(std::move(t));
    lba += frames;
    // Each track starts on a multiple of four frames.
    frame += (frames + 3) / 4 * 4;
  }
  if (!tracks.empty()) return openTracks("CHD", std::move(tracks), gdrom);
  auto flat = std::make_shared<Flat>(data);
  if (auto xbox = openXboxDisc(flat)) return xbox;
  if (auto disc = openIso9660(flat)) return disc;
  if (auto disc = openOpera(flat)) return disc;
  return openCdi(flat);
}

} // namespace gamemusic
