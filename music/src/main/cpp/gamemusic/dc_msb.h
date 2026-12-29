// Dreamcast music kept as notes for Sega's own sound driver ("Manatee"): a sequence bank (.MSB, "SMSB") and the
// instruments with their samples (.MPB, "SMPB"), as files of their own or together in a sound memory image (.MLT,
// "SMLT"). Played the way the driver does it (a step every 4 ms, 48 voices) on a model of the AICA sound chip.
#pragma once

#include <memory>
#include <string>
#include <vector>

#include "internal.h"

namespace gamemusic {

struct MsbSong {
  int number = 0;       // for MsbPlayer: the unit in the file (from 0) * 1000 + the sequence (from 0)
  bool music = false;   // a tune by its notes, not an effect
  bool maybe = false;   // too short for that, but with several notes: a jingle perhaps
  std::string place;    // its number among the file's songs, for the title (empty: the only one)
  int64_t length = 0, loopStart = -1, loopEnd = -1;  // samples at 44,100
  uint64_t notes = 0;   // the same for the same tune in another file (0: not known)
};

bool msbFile(const std::string& path);
// The songs of a sequence bank or a sound memory image that have their instruments at hand.
std::vector<MsbSong> msbSongs(Container& container, const Entry& entry);

class MsbPlayer {
public:
  static constexpr int kRate = 44100;

  MsbPlayer(Container& container, const Entry& entry, int number, int loops, double fadeSeconds, bool effects = true);
  ~MsbPlayer();
  bool ok() const;
  int render(int16_t* stereo, int frames);
  void seek(int64_t sample);
  int64_t position() const;

private:
  struct State;
  std::unique_ptr<State> state_;
};

} // namespace gamemusic
