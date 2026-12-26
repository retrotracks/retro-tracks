// Music packs fans ripped from older consoles: the notes and samples themselves, played by a copy of the console's
// sound chips (Game Music Emu, libvgm, LazyUSF, aopsf).
#pragma once

#include "../readers/readers.h"

namespace gamemusic {

struct PackSong {
  std::string title, artist, game;
  int rate = 44100;
  int64_t samples = 0, loopStart = 0, loopEnd = 0;  // loopEnd > loopStart when it loops
  int64_t play = 0;                                 // what is heard: loops and fade included
};

class PackPlayer {
public:
  virtual ~PackPlayer() = default;
  virtual int rate() const = 0;
  virtual int render(int16_t* stereo, int frames) = 0;
  virtual void seek(int64_t sample) = 0;
  virtual int64_t position() const = 0;
  virtual int64_t length() const { return -1; }  // frames heard in all; -1 when not known or it goes on for ever
  // Is there sound at the place it is at (or the end)? Waits up to `ms` for it. (render() waits as long as it takes.)
  virtual bool ready(int ms) { return ms >= 0; }
  // Whether it keeps places on its way, to jump back to (of a whole console, up to 100 MB). Of no use while all of its
  // sound is kept (see playAhead).
  virtual void keepPlaces(bool) {}
};

// Played ahead on a thread of its own and kept, so that jumping about in it costs nothing: a Nintendo 64, PlayStation or
// Saturn song is made by a copy of the console, some ten times faster than it is heard but from its start. Half a minute
// ahead at first, all of it once it has been listened to for a while. (Up to ten minutes are kept, about 100 MB; past that
// it is played as it goes.)
std::unique_ptr<PackPlayer> playAhead(std::unique_ptr<PackPlayer> player);
// The app is out of sight (or the screen is off): never more than half a minute ahead then, to spare the battery.
void setUnseen(bool on);
// The page with the song's bar is open: all of the song is made at once.
void setBar(bool on);

// True for the endings these players take.
bool packFile(const std::string& path);
// A pack played by a copy of a whole console (Nintendo 64, PlayStation): hearing it costs real work.
bool packCostly(const std::string& path);
// Ordinary music files: MP3, FLAC and so on.
bool musicFile(const std::string& path);
// The songs one file holds (a .nsf or .gbs holds the whole game).
std::vector<PackSong> packSongs(Container& container, const Entry& entry);
std::unique_ptr<PackPlayer> openPack(Container& container, const Entry& entry, int song, bool loopForever);

// Title, artist, album and place from an MP3, FLAC, OGG or M4A; false when there are none.
struct MediaTags {
  std::string title, artist, album;
  int number = 0;
  std::vector<uint8_t> cover;
};
bool mediaTags(const std::shared_ptr<Source>& source, MediaTags& tags, bool withCover);

} // namespace gamemusic
