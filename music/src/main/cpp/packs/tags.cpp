// The names inside ordinary music files, read by FFmpeg.
#include "packs.h"

#include <algorithm>
#include <cstring>

extern "C" {
#include <libavformat/avformat.h>
#include <libavutil/dict.h>
}

namespace gamemusic {

namespace {

struct Reading {
  std::shared_ptr<Source> source;
  int64_t at = 0;
};

int readSome(void* user, uint8_t* out, int length) {
  auto* r = static_cast<Reading*>(user);
  const int64_t take = std::min<int64_t>(length, r->source->size() - r->at);
  if (take <= 0) return AVERROR_EOF;
  if (!r->source->read(r->at, out, size_t(take))) return AVERROR(EIO);
  r->at += take;
  return int(take);
}

int64_t seekTo(void* user, int64_t offset, int whence) {
  auto* r = static_cast<Reading*>(user);
  if (whence & AVSEEK_SIZE) return r->source->size();
  whence &= ~AVSEEK_FORCE;
  const int64_t to = (whence == SEEK_SET ? 0 : whence == SEEK_CUR ? r->at : r->source->size()) + offset;
  if (to < 0) return AVERROR(EINVAL);
  return r->at = to;
}

} // namespace

bool mediaTags(const std::shared_ptr<Source>& source, MediaTags& tags, bool withCover) {
  if (!source) return false;
  av_log_set_callback([](void*, int, const char*, va_list) {});
  Reading reading{source, 0};
  constexpr int kBuffer = 32 << 10;
  AVIOContext* io = avio_alloc_context(static_cast<uint8_t*>(av_malloc(kBuffer)), kBuffer, 0, &reading, readSome, nullptr, seekTo);
  AVFormatContext* format = avformat_alloc_context();
  format->pb = io;
  bool found = false;
  if (avformat_open_input(&format, "", nullptr, nullptr) == 0) {
    auto take = [&](const AVDictionary* from, const char* name, std::string& to) {
      const AVDictionaryEntry* e = from ? av_dict_get(from, name, nullptr, 0) : nullptr;
      if (e && e->value && to.empty()) to = e->value;
    };
    std::string number;
    auto all = [&](const AVDictionary* from) {
      take(from, "title", tags.title), take(from, "artist", tags.artist), take(from, "album", tags.album), take(from, "track", number);
    };
    all(format->metadata);
    for (unsigned i = 0; i < format->nb_streams; ++i) {
      all(format->streams[i]->metadata);
      if (withCover && (format->streams[i]->disposition & AV_DISPOSITION_ATTACHED_PIC) && tags.cover.empty()) {
        const AVPacket& picture = format->streams[i]->attached_pic;
        tags.cover.assign(picture.data, picture.data + picture.size);
      }
    }
    tags.number = std::atoi(number.c_str());
    found = !tags.title.empty() || !tags.artist.empty() || !tags.cover.empty();
    avformat_close_input(&format);
  }
  av_freep(&io->buffer);
  avio_context_free(&io);
  return found;
}

} // namespace gamemusic
