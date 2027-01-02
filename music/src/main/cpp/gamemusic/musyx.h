// Retro Tracks: songs kept as notes in Factor 5's MusyX (GameCube, Nintendo 64). A project (.proj) lists groups: which
// instrument each program of a song is, and each song's sixteen channels at the start; the pool (.pool) holds the
// instruments (little programs, "sound macros"), envelopes, key maps and layers; the directory (.sdir) says where in the
// sample file (.samp) each recording lies; the songs (.song) are files of their own. The formats were learned from
// public write-ups (docs/soundtrack-methods.md); the code is Retro Tracks's own.
#pragma once

#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "internal.h"

namespace gamemusic {

struct MusyxBank {
  std::string name;  // with its folder, when it is made of files
  std::vector<uint8_t> project, pool, directory;
  std::shared_ptr<Source> samples;
  int64_t at = -1;  // where its recordings begin in the pack itself (a cartridge)
  size_t from = 0;  // where it begins there
  bool effects = false;  // it has only sound effects (musyxOwn)
  // (musyxLevels: recordings that are read from a file of their own while they play, by number: where there, how many bytes.)
  // (Rebel Strike's are Vorbis and hold both sides of a stereo sound: `both` gives them by turns, `other` is the number of the right side.)
  struct Stream { std::shared_ptr<Source> file; int64_t from = 0, size = 0, samples = 0; int other = -1; std::function<std::vector<int16_t>()> both; };
  std::map<int, Stream> streams;
  bool shares = false;  // its instruments and recordings may lie in the other banks: numbers mean the same in all of them
};
struct MusyxNotes {
  std::string name;
  std::vector<uint8_t> data;
  size_t from = 0;  // where they lay in their pack
  int bank = -1;   // the bank it belongs to, when that is known
  int setup = -1;  // the number the game starts it by, when that is known
  int group = -1;  // and its group's: then exactly that one plays it
  bool nameless = false;  // its name was made up here
  std::string folder;  // with its last '/', when it is a file of its own
  int effect = -1;  // no notes at all: this instrument of the bank plays the song by itself, being told how long to wait (musyxOwn)
};
struct MusyxSong {
  int index = 0;
  std::string name;
  uint64_t print = 0;  // of what it plays: the same song in another pack has the same
};

class MusyxArchive;
std::shared_ptr<MusyxArchive> openMusyx(std::vector<MusyxBank> banks, std::vector<MusyxNotes> songs);
std::vector<MusyxSong> musyxSongs(MusyxArchive& archive);
uint64_t musyxPrint(const std::vector<uint8_t>& notes);  // 0 when they cannot be read
bool musyxProject(const uint8_t* d, size_t size);
bool musyxNotes(const uint8_t* d, size_t size);
// How many bytes of recordings a directory speaks of: its sample file is that long.
int64_t musyxExtent(const std::vector<uint8_t>& directory);
// The Nintendo 64, whose cartridges keep the parts packed one by one: which one this is ('i' the instruments, 'p' the project, 'd'
// the directory, 0 none of them), and where in the cartridge the directory's recordings begin (looked for from `from` on; -1: nowhere).
char musyxPart(const std::vector<uint8_t>& part);
int64_t musyxRecordingsAt(const std::vector<uint8_t>& directory, const std::vector<uint8_t>& image, size_t from);

// Banks (their recordings still missing) and songs inside one file that holds many: Nintendo's and Genius Sonority's
// archives, a pack without a list, a game's program. `named`: the file's own name, for a song that is alone in it.
struct MusyxParts {
  std::vector<MusyxBank> banks;
  std::vector<MusyxNotes> songs;
};
MusyxParts musyxParts(const std::vector<uint8_t>& pack, const std::string& named);
// Capcom's Resident Evil and Resident Evil 3: one file holds a bank, its recordings and a song; or no song, and an instrument plays it.
MusyxParts musyxOwn(const std::shared_ptr<Source>& file, const std::string& named);
// Factor 5's own (Rogue Squadron II and III): all levels' banks and songs in one piece of a file, with a table that says which are whose. `stream`: the file
// that holds the long recordings of a bank ("dg00021.vsp"). `vorbis`: both sides of such a file, by turns.
MusyxParts musyxLevels(const std::shared_ptr<Source>& pack, const std::function<std::shared_ptr<Source>(int)>& stream, const std::function<std::vector<int16_t>(std::shared_ptr<Source>)>& vorbis);

class MusyxPlayer {
public:
  static constexpr int kRate = 32000;
  // `loops`: 0 = only to be measured or played without an end, else how often before the fade.
  // `version` (playerVersion in gamemusic.h): 1 as it was; 2 (0.8.3): all tracks of a section go round together, back to the song's
  // own loop point (before, each went straight to its region, so a rest there was lost and they drifted apart), and each region's
  // pitch, loudness and volume count.
  MusyxPlayer(std::shared_ptr<MusyxArchive> archive, int index, int loops, double fadeSeconds, int version = 1000000);
  ~MusyxPlayer();
  bool ok() const;
  int render(int16_t* stereo, int frames);
  void seek(int64_t sample);
  int64_t position() const;
  void measure(int64_t& length, int64_t& loopStart, int64_t& loopEnd);

private:
  struct State;
  std::unique_ptr<State> state_;
};

} // namespace gamemusic
