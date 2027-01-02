// Retro Tracks: songs kept as notes for the sound library that Nintendo gave every GameCube maker (its "SYN" and "SEQ"): a wave table (.wt) with instruments,
// envelopes and where each recording lies in the sample file (.pcm), and the notes as a MIDI file. Resident Evil 4 (all in one file), Pokemon Box, Outlaw Golf.
// The code is Retro Tracks's own.
#pragma once

#include <memory>
#include <string>
#include <vector>

#include "internal.h"

namespace gamemusic {

// One song: its wave table, its recordings (from `at` on), its notes: a MIDI file, or only the events of its one track (480 ticks a beat).
struct SynParts {
  std::string name;
  std::vector<uint8_t> table, notes;
  std::shared_ptr<Source> samples;
};
struct SynSong;
std::shared_ptr<SynSong> openSyn(const SynParts& parts);  // null: not one
bool synTable(const std::vector<uint8_t>& table);
// Resident Evil 4's "bio4midi.dat": its songs, one bank after the other (`list`: where each begins).
std::vector<SynParts> synBanks(const std::shared_ptr<Source>& file, const std::vector<uint8_t>& list);

class SynPlayer {
public:
  static constexpr int kRate = 32000;
  // `loops`: 0 = only to be measured or played without an end, else how often before the fade.
  SynPlayer(std::shared_ptr<SynSong> song, int loops, double fadeSeconds);
  ~SynPlayer();
  bool ok() const;
  int render(int16_t* stereo, int frames);
  void seek(int64_t sample);
  int64_t position() const;
  void measure(int64_t& length, int64_t& loopStart, int64_t& loopEnd) const;

private:
  struct State;
  std::unique_ptr<State> state_;
};

} // namespace gamemusic
