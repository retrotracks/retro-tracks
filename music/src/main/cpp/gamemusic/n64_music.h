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

// Null when the cartridge keeps its music in a way that is not known. The last one read is kept for the next call.
std::shared_ptr<N64Rom> n64Rom(Source& image);
const std::vector<N64Song>& n64Songs(const N64Rom& rom);
// Where its music lies and how it is kept: "<way>:songs=<how many>@<first>-<last>,bank=<its place>+<its number>/<rate>/<samples>…"
const std::string& n64Found(const N64Rom& rom);

class N64Player {
public:
  N64Player(std::shared_ptr<N64Rom> rom, const N64Song& song, int loops, double fadeSeconds);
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

} // namespace gamemusic
