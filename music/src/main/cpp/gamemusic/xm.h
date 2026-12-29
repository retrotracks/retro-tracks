// FastTracker 2's songs ("Extended Module"), as some cartridges hold them whole (Top Gear Rally).
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>

namespace gamemusic {

struct XmSong;
// Null when the bytes are no such song, or a damaged one.
std::shared_ptr<XmSong> xmSong(const uint8_t* bytes, size_t size);

// A song made of samples and the rows they are played in, whoever's format it is.
class TrackerPlayer {
public:
  virtual ~TrackerPlayer() = default;
  virtual bool ok() const = 0;
  virtual int64_t position() const = 0;
  virtual void measure(int64_t& length, int64_t& loopStart, int64_t& loopEnd) const = 0;
  virtual int render(int16_t* stereo, int frames) = 0;
  virtual void seek(int64_t sample) = 0;
};

constexpr int kXmRate = 44100;
// loops 0: for ever; else as many rounds, then the fade.
std::unique_ptr<TrackerPlayer> xmPlayer(std::shared_ptr<const XmSong> song, int loops, double fadeSeconds);

} // namespace gamemusic
