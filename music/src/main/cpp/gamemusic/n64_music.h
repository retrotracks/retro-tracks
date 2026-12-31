// Nintendo 64 music read from the cartridge itself: the notes and the instrument samples, played by our own copy of
// the console's sound library. Two ways of keeping them are known: Nintendo's standard one (an "S1" song file and a
// "B1" instrument bank, used as they are by many games), and Banjo-Tooie's.
#pragma once

#include <memory>
#include <string>
#include <vector>

#include "internal.h"

namespace gamemusic {

struct N64Rom;  // all that was read from one cartridge

struct N64Song {
  std::string title;
  int number = 0;             // what stays the same for this song from one look to the next
  int sequence = 0;           // which notes
  uint32_t parts = ~0u;       // the tracks that are heard (a song can hold the versions of several areas at once)
  int tempo = 0;              // beats a minute, 0 for what the notes say
};

// A song's version for one place has the song's own number plus this, once for the first, twice for the second...
constexpr int kPlaceVersion = 10000;

// Null when the cartridge keeps its music in a way that is not known. The last one read is kept for the next call.
// `recipe`: what the database says of this very release (see n64Found below), empty when it does not know it. Where songs had
// several sets of instruments to choose from, each gets the one it was checked with.
std::shared_ptr<N64Rom> n64Rom(Source& image, const std::string& recipe = {});
// Songs kept as recordings, packed like the instruments' samples (F-Zero X, whose thirty racers left no time for notes).
struct N64Stream {
  int64_t at = 0, size = 0, book = 0;  // in the cartridge
  int64_t loopStart = -1, samples = 0;
  int rate = 22050;
};
const std::vector<N64Stream>& n64Streams(const N64Rom& rom);
const std::vector<N64Song>& n64Songs(const N64Rom& rom);
// Where its music lies and how it is kept: "<way>:songs=<how many>@<first>-<last>,bank=<its place>+<its number>/<rate>/<samples>…"
const std::string& n64Found(const N64Rom& rom);

class N64Player {
public:
  // `version`: the player this game was checked with (playerVersion() in gamemusic.h). What each one changed:
  //   2 (0.8.3): a rest at the start of a loop is kept when the song comes round. Before, each instrument came in early by the
  //      length of its own rest, so that from the second round on they played different places of the song.
  N64Player(std::shared_ptr<N64Rom> rom, const N64Song& song, int loops, double fadeSeconds, int version);
  ~N64Player();
  bool ok() const;
  int rate() const;
  int render(int16_t* stereo, int frames);
  void seek(int64_t sample);
  int64_t position() const;
  void measure(int64_t& length, int64_t& loopStart, int64_t& loopEnd);
  // How many notes have an instrument that plays them, and how many do not.
  void notes(int& found, int& missing) const;

private:
  struct State;
  std::unique_ptr<State> state_;
};

// LZO1X, unpacked; empty when the bytes are no such stream or don't give `size` bytes.
std::vector<uint8_t> unpackLzo(const uint8_t* packed, size_t available, size_t size);
// Rob Northen's packing ("RNC"), both ways; `end`: the place after it. Empty when it is no such file, or damaged.
std::vector<uint8_t> rncPlain(const uint8_t* packed, size_t available, size_t& end);

} // namespace gamemusic
