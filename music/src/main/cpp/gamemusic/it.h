// Impulse Tracker's songs, taken apart into tables: how Griptonite's DS games keep their music ("SoundData.rom": The Urbz, LEGO Star Wars II,
// Narnia, Eragon, Pirates of the Caribbean...).
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "internal.h"

namespace gamemusic {

struct ItSong;

// A DS game's library of such songs: the tables in memory, the samples read as a song needs them.
class ItLibrary {
public:
  // Null when the file is no such library.
  static std::shared_ptr<ItLibrary> open(std::shared_ptr<Source> source);
  size_t songs() const { return tables_[0].size(); }
  std::shared_ptr<ItSong> song(size_t index) const;  // null when it is damaged

private:
  enum { kSongs, kInstruments, kSamples, kPatterns, kSounds, kEnvelopes, kNotes, kWhich, kTicks, kLevels, kTables };
  std::shared_ptr<Source> source_;
  std::vector<uint8_t> head_;  // all before the first sample's sound
  std::vector<uint32_t> tables_[kTables];
  bool words_ = false;         // lengths counted in blocks of four bytes (the later games)
};
bool itLibraryHead(const uint8_t* bytes, size_t size, int64_t file);  // do these first 40 bytes begin one?

class ItPlayer {
public:
  static constexpr int kRate = 44100;
  // loops 0: for ever; else as many rounds, then the fade.
  ItPlayer(std::shared_ptr<const ItSong> song, int loops, double fadeSeconds);
  ~ItPlayer();
  bool ok() const;
  int64_t position() const;
  void measure(int64_t& length, int64_t& loopStart, int64_t& loopEnd) const;
  int render(int16_t* stereo, int frames);
  void seek(int64_t sample);

private:
  struct State;
  std::unique_ptr<State> s_;
};

} // namespace gamemusic
