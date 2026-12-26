// The Game Boy Advance without picture: its processor, timers, transfers and sound, run to hear the music of games whose
// sound program is not the one most games share (that one is read directly, see gamemusic/nintendo.cpp). Such a program
// mixes its songs itself, so there are no notes to write down: a song is played by letting the game's own program run.
#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace gamemusic {

struct GbaCall {
  uint32_t function = 0;   // its address; bit 0: short instructions
  uint64_t time = 0;
  uint32_t r[4] = {};      // what it was given
  int parent = -1;         // the call it lies in
  bool interrupt = false;  // under an interrupt
  bool back = false;       // it has returned (while it was watched)
};

class GbaMachine {
public:
  explicit GbaMachine(std::shared_ptr<const std::vector<uint8_t>> rom);
  ~GbaMachine();
  bool ok() const;
  std::string title() const;

  // Marks every page (kUsedPage bytes) of the cartridge that is read from now on; `pages` has to reach over 32 MB.
  void used(uint8_t* pages);

  static constexpr double kClocks = 16777216.0;  // a second
  static constexpr uint64_t kFrame = 280896;
  static constexpr int kRate = 32768;            // samples a second, as the console itself gives them out

  void power();
  // Runs until this moment, or the first function call after it (so that a state always lies at the same place).
  void run(uint64_t until);
  uint64_t clock() const;
  bool lost() const;
  std::string where() const;

  void keep(std::vector<uint8_t>& state) const;
  void back(const std::vector<uint8_t>& state);

  // At the start of a function: what it is given, and running on until it has returned.
  uint32_t given(int which) const;
  void given(int which, uint32_t value);
  uint32_t function() const;                     // the one just entered
  uint8_t memory(uint32_t address) const;        // main and fast memory only
  void memory(uint32_t address, uint8_t value);
  uint8_t byte(uint32_t address) const;          // the same, and the cartridge
  uint32_t size() const;                         // the cartridge's
  bool finish(uint64_t most);
  // The game stands still from here on (once no interrupt is being served): only interrupts go on, and this function of
  // the sound program is called at every picture (0 = none).
  // (Tick 2: nothing is called, but the number at the first place given is kept at the second one: some games count the
  // pictures since their program was last heard of, and turn the sound off after a while.)
  bool stand(uint32_t tick, const uint32_t* given, uint64_t most);
  // Numbers in memory that are so much further than in an earlier state.
  std::vector<uint32_t> counted(const std::vector<uint8_t>& before, int by) const;
  bool standing() const;

  // What comes out: left, right, left ... since the last clear.
  bool listen = false;
  std::vector<int16_t> out;

  // Watching: every call is noted.
  bool watching = false;
  std::vector<GbaCall> calls;
  // Who fills the memory the sound is taken from: the calls that were open at that moment, the innermost last.
  bool watchSound = false;
  std::vector<std::pair<int, uint32_t>> filled;  // call and how many times, of the innermost ones

  // What the game's program hands to a function, wherever it calls it: every value of one of the four.
  std::vector<uint32_t> handed(uint32_t function, int which) const;
  // The other addresses of a list this one stands in.
  std::vector<uint32_t> listed(uint32_t address) const;
  // Other things in the cartridge of the same shape: numbers where it has numbers, places where it has places.
  std::vector<uint32_t> shaped(uint32_t address) const;
  // The songs of two well-known music players (GAX and Krawall), known by what stands in front of each of them.
  std::vector<uint32_t> heads() const;
  // Where in memory one of these places stands just now.
  std::vector<uint32_t> held(const std::vector<uint32_t>& places) const;

  // What a function reads before it writes it, from its start on.
  void follow(size_t most);
  std::vector<uint32_t> read;

private:
  struct Inside;
  std::unique_ptr<Inside> in_;
};

// What a cartridge says about itself; empty when this is none.
bool gbaCartridge(const uint8_t* head, size_t size);

} // namespace gamemusic
