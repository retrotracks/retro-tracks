// Retro Tracks: songs kept as notes in the sound archives of the 3DS, the Wii, the Wii U and the Switch (BCSAR, BRSAR,
// BFSAR): the sequences, the banks they play through and the waves those banks name.
#pragma once

#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "internal.h"

namespace gamemusic {

struct NwSequence {
  int index = 0;       // in the archive's list of sounds
  std::string name;
  uint32_t file = 0, start = 0;
  int bank = -1;
  bool shared = false;  // many sounds in one file: mostly effects
};

// Opens a file that lies next to the archive (some keep their waves outside); may be empty.
using NwBeside = std::function<std::shared_ptr<Source>(const std::string& path)>;

class NwArchive;
std::shared_ptr<NwArchive> openNwArchive(std::shared_ptr<Source> file, NwBeside beside = {});
std::vector<NwSequence> nwSequences(NwArchive& archive);
class NwSeqPlayer {
public:
  static constexpr int kRate = 32728;
  // `loops` as for the DS: 0 = only to be measured or played without an end, else how often before the fade.
  NwSeqPlayer(std::shared_ptr<NwArchive> archive, int index, int loops, double fadeSeconds);
  ~NwSeqPlayer();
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
