// A song of Impulse Tracker's, as its player (it.cpp) wants it.
#pragma once

#include "it.h"

namespace gamemusic {

struct ItCell { uint8_t note = 255, instrument = 0, volume = 255, effect = 0, value = 0; };  // 255: none. Notes 126: cut, 127: let go
struct ItPattern { int rows = 64; std::vector<ItCell> cells; };
struct ItEnvelope {
  bool on = false, loops = false, holds = false;  // holds: goes round there as long as the key is down
  int loopStart = 0, loopEnd = 0, holdStart = 0, holdEnd = 0;
  std::vector<std::pair<int, int>> points;  // tick, level
};
struct ItInstrument {
  int next = 0, check = 0, action = 0;  // what becomes of the note before; which notes count as the same, and what becomes of them
  int fade = 0, sway = 0, middle = 60, global = 128, pan = -1;
  uint8_t notes[120] = {}, samples[120] = {};  // samples: from 1
  ItEnvelope volume, place, pitch;
};
struct ItSample {
  std::vector<float> data;
  int64_t loopStart = 0, loopEnd = 0, holdStart = 0, holdEnd = 0;  // none when equal
  int volume = 64, global = 64, vibratoSpeed = 0, vibratoDepth = 0, vibratoRate = 0, vibratoShape = 0;
  double rate = 8363;  // at note 60
};
struct ItSong {
  int channels = 0, speed = 6, tempo = 125, global = 128;
  std::vector<uint8_t> volume, pan, order;  // order 254: skipped, 255: the end
  std::vector<ItPattern> patterns;
  std::vector<ItInstrument> instruments;
  std::vector<ItSample> samples;
};

} // namespace gamemusic
