// Dreamcast and NAOMI music kept as notes for the sound driver of Sega's AM2: a pack ("DTPK") with the songs, the
// instruments, their samples and the echo's program in one. Virtua Fighter 3tb and Shenmue have a file for each song.
// Played the way the driver does it (a step every 4 ms, 64 voices) on the model of the sound chip in dc_aica.h.
#pragma once

#include <memory>
#include <string>
#include <vector>

#include "dc_msb.h"

namespace gamemusic {

// It is told by its first bytes: a pack as a file of its own, or an "AFS" archive that has some among its files.
bool dtpkFile(Container& container, const Entry& entry);
// The songs; MsbSong::number is the pack's place in the archive * 1000 + the song in the pack.
std::vector<MsbSong> dtpkSongs(Container& container, const Entry& entry);

class DtpkPlayer {
public:
  static constexpr int kRate = 44100;

  DtpkPlayer(Container& container, const Entry& entry, int number, int loops, double fadeSeconds, bool effects = true);
  ~DtpkPlayer();
  bool ok() const;
  int render(int16_t* stereo, int frames);
  void seek(int64_t sample);
  int64_t position() const;

private:
  struct State;
  std::unique_ptr<State> state_;
};

} // namespace gamemusic
