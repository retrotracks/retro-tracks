#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace gamemusic {

// A stretch that lies within `size` bytes. (Numbers out of a damaged file can be so big that offset + length runs over.)
inline bool liesIn(int64_t offset, uint64_t length, int64_t size) { return offset >= 0 && offset <= size && length <= uint64_t(size - offset); }

class Source {
public:
  virtual ~Source() = default;
  virtual int64_t size() const = 0;
  // Fills exactly length bytes or fails; reads past the end fail.
  virtual bool read(int64_t offset, void* destination, size_t length) = 0;
  // Retro Tracks: a player that takes a whole cartridge into memory marks in here which pages of it it used (keep.cpp
  // asks for that). Null: nobody wants to know. To be asked for before reading.
  virtual std::shared_ptr<std::vector<uint8_t>> pages() { return nullptr; }
  // Retro Tracks: a number that tells this content from any other, where that is cheaper than reading in it (a big file in a
  // zip). 0: not known.
  virtual uint64_t likeness() { return 0; }
};
constexpr int64_t kUsedPage = 256;

std::shared_ptr<Source> openFile(const std::string& path);
std::shared_ptr<Source> openDescriptor(int fd);
std::shared_ptr<Source> slice(std::shared_ptr<Source> parent, int64_t offset, int64_t size);

struct Entry {
  std::string path;  // inside the image, '/'-separated, no leading slash
  int64_t offset = 0;
  int64_t size = 0;
};

class Container {
public:
  virtual ~Container() = default;
  virtual const char* format() const = 0;
  virtual const std::vector<Entry>& files() const = 0;
  virtual std::shared_ptr<Source> open(const Entry& entry) = 0;
  const Entry* find(const std::string& path) const;
  // Retro Tracks: what can be listed without opening a GameCube or Wii disc's archives (Twilight Princess has two thousand:
  // files() opens them all), and everything below one folder, only the archives that lie there opened.
  virtual const std::vector<Entry>& listed() const { return files(); }
  virtual std::vector<Entry> under(const std::string& folder) const;
  // Retro Tracks: the whole disc, for games that keep their data outside its list of files. Null when there is no such thing.
  virtual std::shared_ptr<Source> image() { return nullptr; }

  // Retro Tracks: what was worked out once about a file of this container, kept while it is open (album.cpp).
  std::mutex noteLock;
  std::map<std::string, std::shared_ptr<void>> notes;

protected:
  virtual const Entry* findFolded(const std::string& path) const;
};

// Null when the image is not one of the supported layouts.
std::unique_ptr<Container> openContainer(std::shared_ptr<Source> image);


// The player's own BootMii keys.bin or otp.bin, or the common key cut from one: Wii partitions cannot be read
// without it. Returns where the key sits in those bytes, -1 when they do not hold it.
int validatedWiiKeyOffset(const uint8_t* data, size_t size);
int setWiiKeys(const uint8_t* data, size_t size);

struct Track {
  std::string file;
  int subsong = 0;
  std::string title;
  int sampleRate = 0;
  int channels = 0;
  int64_t samples = 0;
  bool loops = false;
  int64_t loopStart = 0;
  int64_t loopEnd = 0;
  std::string codec;
  // Linear gain bringing the track to the app's level, measured on its opening; 1 when unmeasured.
  float gain = 1;
  float tone = 0;             // how far notes stand out: -0.58 is wind or rain, music lies below -0.7 (0: not heard)
  // Retro Tracks: music, or a sound (effects, voices, noises, short fanfares); what is heard, in seconds, loops and
  // fade included; and the names a file carries itself.
  bool music = true;
  bool jingle = false;        // music, but only a short tune (a fanfare, "level clear", an ocarina song)
  int notes = 0;              // a short sound: how many different notes are held in it, and for how much of it (0: not looked at)
  float held = 0;
  double play = 0;
  std::string artist, album;
  int number = 0;
  std::string about;  // what the game itself calls it (folders and all): only to tell music from sounds while scanning

  double seconds() const { return sampleRate > 0 ? double(samples) / sampleRate : 0; }
};

// Every playable stream, sorted into music and sounds. `album`: the files are a soundtrack already (a fan pack, MP3s)
// and not a game's own. `step` hears how far it is; false stops the work.
std::vector<Track> scanAlbum(Container& container, bool album, const std::function<bool(int done, int total)>& step = {});
// What is known of the game before it is scanned: 3 its finished list, 2 where its music lies, 1 where it lies in another
// release of it, 0 nothing. And whether the finished lists are used at all (the PC tool that makes them must not).
int gameKnown(Container& container);
bool answerOf(const std::string& print, std::vector<Track>& tracks);
void useAnswers(bool on);
void scanFresh(bool on);  // (the PC tool: the game itself is searched afresh, a known one inside it is not)
// For the PC tool: how much louder some of a known game's songs have to be made (8 = the most: they hardly sound).
std::string songLevels(Container& container, int songs, int seconds);
// Which songs of a finished list, played by a sound chip, say nothing for so long (the scan hears four of a set only).
std::vector<size_t> silentSongs(Container& container, const std::vector<Track>& tracks, int seconds);
// And the files of a disc that are several woven files in one (xaUnglue), and what they were taken apart into.
std::vector<std::string> gluedFiles(Container& container);

// Retro Tracks: tells the scan that is running to give up at once, from any thread (false again before the next one).
// Playing is not touched. A scan also gives up on one file by itself when that file takes far too long.
void scanCancel(bool stop);
// A thread that looks through games says so (and says when it is done): from then on Stop also ends its reading while a
// game is only being opened, not just while it is scanned.
// `stop`: tells this one look alone to give up, for good; several looks run at once, each on a thread of its own.
void scanThread(bool on, std::shared_ptr<std::atomic<bool>> stop = nullptr);
// Every scan running now is given up for good, whatever Stop says later: for a reader that would not come back.
void scanAbandon();
// True on a scanning thread that was told to stop: its file reads fail from then on.
bool scanStopped();
// While one of these lives, scanStopped() on this thread is true once `stop` has said so (asked ten times a second): for
// long jobs that are no look, such as keeping a game's songs.
class StopAsk {
public:
  explicit StopAsk(const std::function<bool()>& stop);
  ~StopAsk();
  StopAsk(const StopAsk&) = delete;
  StopAsk& operator=(const StopAsk&) = delete;
};
// How many files of the last scan on this thread were given up on for taking too long.
int scanCutShort();

// The games of a console share one player. When it is changed for the sake of some of them, those the change was not made for or
// not found right with keep the player they were checked with: its number stands in the database ("@player", see
// music/solutions/players.txt). Every other game gets the newest.
constexpr int kNewestPlayer = 1000000;
int playerVersion(Container& container);

class Player {
public:
  Player(Container& container, const Track& track, bool loopForever);
  ~Player();
  Player(const Player&) = delete;
  Player& operator=(const Player&) = delete;

  bool ok() const;
  int sampleRate() const;
  // Interleaved stereo 16-bit; returns frames written, 0 at the end.
  int render(int16_t* stereo, int frames);
  void seek(int64_t sample);
  // False when the sound at this place is still being made (see playAhead) and isn't there within `ms`.
  bool ready(int ms);
  int64_t position() const;
  // For listening: songs made by a copy of a console (Nintendo 64, PlayStation and Saturn sets and songs) are played
  // ahead on a thread of their own, so that jumping about in them is at once. (Not for one played for ever.)
  void playAhead();
  // It is a recording, not notes played: any place of it is reached quickly.
  bool recorded() const;

private:
  struct State;
  std::unique_ptr<State> state_;
};

} // namespace gamemusic
