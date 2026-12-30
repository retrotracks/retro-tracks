// FastTracker 2's songs ("Extended Module"), as some cartridges hold them whole (Top Gear Rally).
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace gamemusic {

struct XmSong;
// Null when the bytes are no such song, or a damaged one.
std::shared_ptr<XmSong> xmSong(const uint8_t* bytes, size_t size);

// The same songs repacked for the DS by a library about a hundred of its games use (its files are called "music.bin", "songset.bin", "music.dsxmp"...): many
// songs beside one set of instruments. Null when the bytes are no such set.
struct XmSet;
std::shared_ptr<XmSet> xmSet(std::vector<uint8_t> bytes);
// Whether a file of `size` bytes that begins with these 16 can be one.
bool xmSetHead(const uint8_t* head, int64_t size);
size_t xmSetCount(const XmSet& set);
std::shared_ptr<XmSong> xmSetSong(const XmSet& set, size_t which);
// A song of the "LS_SOUND" library of some DS games (Worms: Open Warfare, Xiaolin Showdown...): its rows (".ls"), its table of instruments ("...info.dat") and
// the game's sound archive with the samples. The first two may be packed (RNC, the second way).
bool lsSongHead(const uint8_t* head, int64_t size);
std::shared_ptr<XmSong> lsSong(const std::vector<uint8_t>& song, const std::vector<uint8_t>& info, const std::vector<uint8_t>& archive);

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
// loops 0: for ever; else as many rounds, then the fade. straight: places left and right in a straight line, as the DS's sound chip does, not by FastTracker's curve.
std::unique_ptr<TrackerPlayer> xmPlayer(std::shared_ptr<const XmSong> song, int loops, double fadeSeconds, bool straight = false);

} // namespace gamemusic
