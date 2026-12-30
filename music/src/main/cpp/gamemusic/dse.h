// Procyon Studio's sound driver on the DS ("smdl" songs, "swdl" banks): Pokemon Mystery Dungeon Explorers, Luminous Arc 2, Sands of Destruction, 999, Professor Layton.
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "internal.h"

namespace gamemusic {

struct DseBank;

// A game's banks by their numbers: a song names the banks its tracks use, and a bank the one that holds its samples.
class DseBanks {
public:
  struct Place { std::string path; std::shared_ptr<Source> file; int64_t offset = 0; int number = 0; std::string label; };
  void add(const std::string& path, std::shared_ptr<Source> file, int64_t offset, int64_t size);  // what begins with "swdl" there
  const Place* find(int number, const std::string& near, const std::string& label) const;

private:
  std::vector<Place> places_;
};

// Where such songs and banks lie in a file: each its own, or several packed in one, also squeezed ("LPC2", "GFSP": Professor Layton 3 and 4).
struct DsePlace { std::shared_ptr<Source> file; int64_t offset = 0, size = 0; bool song = false; };
std::vector<DsePlace> dsePlaces(std::shared_ptr<Source> file, int64_t size);

// What is written in such a file's head: its label ("BGM_BATTLE_01"), without an ending. Empty: another file.
std::string dseLabel(const uint8_t* head, size_t size);
// Its length by its own head, or 0 when these 0x40 bytes don't begin a song (or a bank).
int64_t dseSize(const uint8_t* head, bool song);

class DsePlayer {
public:
  static constexpr int kRate = 44100;
  // loops 0: for ever; else as many rounds, then the fade. sounds: false to learn only how long it is.
  DsePlayer(const std::vector<uint8_t>& song, const std::string& path, const DseBanks& banks, int loops, double fadeSeconds, bool sounds = true);
  ~DsePlayer();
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
