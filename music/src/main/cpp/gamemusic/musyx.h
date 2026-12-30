// Retro Tracks: songs kept as notes in Factor 5's MusyX (GameCube, Nintendo 64). A project (.proj) lists groups: which
// instrument each program of a song is, and each song's sixteen channels at the start; the pool (.pool) holds the
// instruments (little programs, "sound macros"), envelopes, key maps and layers; the directory (.sdir) says where in the
// sample file (.samp) each recording lies; the songs (.song) are files of their own. The formats were learned from
// public write-ups (docs/soundtrack-methods.md); the code is Retro Tracks's own.
#pragma once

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
};
struct MusyxNotes {
  std::string name;
  std::vector<uint8_t> data;
  size_t from = 0;  // where they lay in their pack
  int bank = -1;   // the bank it belongs to, when that is known
  int setup = -1;  // the number the game starts it by, when that is known
  bool nameless = false;  // its name was made up here
  std::string folder;  // with its last '/', when it is a file of its own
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
