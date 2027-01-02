// Arduboy games (arduboy.cpp): the program of a small computer as text (.hex). Their songs lie in it as lists of notes for two
// beepers, in the two shapes the console's own libraries brought: scores (a note begins or ends, then a time) and tones (a pitch
// and how long).
#pragma once

#include "../packs/packs.h"

namespace gamemusic {

struct ArduSong {
  int at = 0;               // where it begins in the program
  bool score = false;       // else: tones
  double seconds = 0;       // of one round
  bool loops = false;
  int notes = 0, pitches = 0;
  bool tune = false;        // else: a noise
};

// "rom.avr": what the program's lines of text say, in its place.
std::unique_ptr<Container> openArduboy(const std::shared_ptr<Source>& image);
std::vector<ArduSong> arduSongs(Source& program);
std::unique_ptr<PackPlayer> openArduSong(const std::shared_ptr<Source>& program, int number, bool forever);
inline bool arduProgram(const std::string& path) { return path == "rom.avr"; }

} // namespace gamemusic
