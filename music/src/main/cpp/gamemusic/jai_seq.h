// Retro Tracks: GameCube songs kept as notes, in Nintendo's first JAudio. The sound set-up file (.aaf) names the
// instrument banks (IBNK), the wave systems (WSYS: which waves lie where in the .aw files beside it) and the list of
// songs (BARC), whose notes (BMS) lie in one archive under Seqs/. The formats were learned from public write-ups
// (docs/soundtrack-methods.md, GameCube); the code is Retro Tracks's own.
#pragma once

#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "internal.h"

namespace gamemusic {

struct JaiSequence {
  int index = 0;  // in the archive's list of songs
  std::string name;
  bool sounds = false;  // the game's sound effects, played as a "song"
};

// Opens a file by its path from the set-up file's folder ("Seqs/JaiArcS.arc", "Banks/x.aw"); may be empty.
using JaiBeside = std::function<std::shared_ptr<Source>(const std::string& path)>;

class JaiArchive;
std::shared_ptr<JaiArchive> openJaiArchive(std::shared_ptr<Source> setup, JaiBeside beside);
// The same set-up kept inside the game's program (Super Mario Sunshine), found by its first bank.
std::shared_ptr<JaiArchive> findJaiArchive(std::shared_ptr<Source> program, JaiBeside beside);
// The later layout keeps each song in a file of its own (".bms"), named by its path from the set-up's folder.
void addJaiSongFile(JaiArchive& archive, const std::string& path);
bool jaiHasSongs(const JaiArchive& archive);
std::vector<JaiSequence> jaiSequences(JaiArchive& archive);

class JaiSeqPlayer {
public:
  static constexpr int kRate = 32000;
  // `loops`: 0 = only to be measured or played without an end, else how often before the fade.
  JaiSeqPlayer(std::shared_ptr<JaiArchive> archive, int index, int loops, double fadeSeconds);
  ~JaiSeqPlayer();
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
