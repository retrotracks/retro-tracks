// Saturn music played by the game's own sound driver: Sega's standard driver (SDDRVS.TSK), a tone bank (the
// instruments, .TON) and a sequence bank (the notes, .SEQ), loaded into the sound memory as a game loads them, on our
// copy of the Saturn's sound CPU (Musashi 68000) and sound chip (MAME's SCSP, third_party/soundtrack/saturn).
// Banks are found as files of their own, inside other files (sound memory images, archives), and inside Sega's PRS
// packed files.
#pragma once

#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "internal.h"

namespace gamemusic {

struct SaturnSong {
  std::string seqFile;      // the file that holds the sequence bank
  int64_t seqAt = 0;        // where in it (after unpacking)
  int song = 0;             // which song of the bank
  int songs = 1;            // how many the bank holds (one alone is music; effects come many to a bank)
  std::string tonFile;      // the file that holds the tone bank that goes with it
  int64_t tonAt = 0, tonSize = 0;
  // Further tone banks, by the number the song asks for them (all other numbers: the one above).
  struct Tone { int number = 0; std::string file; int64_t at = 0, size = 0; };
  std::vector<Tone> more;
  // Where the driver stands, when it is no file of its own.
  std::string driverFile;
  int64_t driverAt = 0;
  static constexpr int kDriver = 16;  // (its number among the banks behind tonFile in path())
  std::string title;
  int64_t length = 0, loopStart = -1, loopEnd = -1;  // samples at 44,100, one time through (loopEnd = length)

  // "<seqFile>/@score~saturn~<song>~<seqAt>~<tonAt>~<tonSize>~<tonFile>.satseq": all that is needed to play it again.
  // (Behind tonFile, for each further bank: "*<number>~<at>~<size>~<file>".)
  std::string path() const;
};

// The songs of a Saturn disc that uses Sega's driver; empty for the others. `stop` is asked now and then.
std::vector<SaturnSong> saturnSongs(Container& container, const std::function<bool()>& stop = {});
// A song back from its path().
bool saturnSongFrom(const std::string& path, SaturnSong& song);
// The song's length and loop from its notes (path() of a song found earlier), without playing it.
bool saturnMeasure(Container& container, SaturnSong& song);

class SaturnPlayer {
public:
  // A whole sound memory as a game left it, its first commands already in it (a ripped .ssf, for tests).
  explicit SaturnPlayer(std::vector<uint8_t> memory);
  SaturnPlayer(Container& container, const SaturnSong& song, int loops, double fadeSeconds);
  ~SaturnPlayer();
  bool ok() const;
  static constexpr int kRate = 44100;
  int rate() const { return kRate; }
  int render(int16_t* stereo, int frames);
  void seek(int64_t sample);
  int64_t position() const;

private:
  struct State;
  std::unique_ptr<State> state_;
};

} // namespace gamemusic
