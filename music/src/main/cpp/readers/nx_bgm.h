// Nintendo's music rules (Sound/Bgm/bgm.Product.<version>.byml.zs; seen in Ocarina of Time on the Switch 2): which
// sound files the game plays together, which follow each other and when. The game asks these rules what to play as it
// goes; here they are followed for one state of the game at a time (day, night, a fight), and each state is a song.
#pragma once

#include "readers.h"

#include <functional>
#include <memory>

namespace gamemusic {

// What the rules need to know of a sound file; seconds 0 = it is not there.
struct NxSound {
  double seconds = 0, loopStart = 0, loopEnd = 0;  // loopEnd > loopStart when it goes round
  int rate = 0;
};
using NxSoundOf = std::function<NxSound(const std::string& path)>;

// One file starting to sound.
struct NxCue {
  std::string file;
  double start = 0;  // seconds from the song's beginning
  double volume = 1;
  double until = -1;  // when it is cut off (a file that would go round for ever); -1: it sounds to its own end
  double fade = 0;    // seconds it takes to die away after that
  bool loops = false;
};

struct NxSong {
  int number = 0;  // stays the same whatever files are there
  std::string title;
  std::vector<std::string> files;
  double play = 0;  // seconds heard, a fade included
  double loopStart = 0, loopEnd = 0;
  double fade = 0;  // at the end
};

// A song's files in the order they start, the same every time.
class NxWalk {
public:
  ~NxWalk();
  bool next(NxCue& cue);  // false when nothing more comes

private:
  friend class NxRules;
  NxWalk();
  struct State;
  std::unique_ptr<State> state_;
};

class NxRules {
public:
  // The rules in this file; null when it holds none.
  static std::shared_ptr<NxRules> of(Container& container, const Entry& entry);
  ~NxRules();
  // Every song made of two or more files, and the one of that number (empty title: there is none).
  std::vector<NxSong> songs(const NxSoundOf& sound) const;
  NxSong song(int number, const NxSoundOf& sound) const;
  std::unique_ptr<NxWalk> walk(int number, const NxSoundOf& sound) const;
  // Every file that is only a part of a piece (also those a song didn't come by: the game picks them by chance).
  std::vector<std::string> parts() const;

private:
  friend class NxWalk;
  struct Data;
  std::unique_ptr<Data> data_;
};

bool nxRulesFile(const std::string& path);

} // namespace gamemusic
