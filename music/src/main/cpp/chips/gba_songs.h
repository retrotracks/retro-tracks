// Which songs a Game Boy Advance game has that mixes its music by itself, and how to ask it for each of them.
// The game is run by itself for a while. Where music begins, the functions called right before are called again with
// other numbers (or with the other values the game's program hands to them): the one where every value brings other
// music is the one that plays a song. What keeps the music going is the function that fills the memory the sound is taken
// from; with only that left running, a song plays to its end whatever the game would have done.
#pragma once

#include <functional>
#include <string>

#include "gba.h"

namespace gamemusic {

struct GbaRecipe {
  uint64_t at = 0;             // the moment: the start of a function
  uint32_t which = 0;          // which of the things it is given is the song (0-3), or the place in memory where that stands
  int after = 0;               // pictures the game goes on for before it stands still
  uint32_t tick = 0;           // what is called at every picture then (0 nothing, 1 the game does not stand still)
  uint32_t given[4] = {};
};

struct GbaSong {
  uint32_t number = 0;
  bool music = false, notes = false;
  double seconds = 0, loop = -1;
  std::vector<float> tones;  // how loud every part of the scale is on average, over one round

  // One tune, begun at two places: as long a round, and the same in it.
  bool same(const GbaSong& other) const;
};

struct GbaFinds {
  std::vector<GbaRecipe> recipes;
  std::vector<std::vector<GbaSong>> songs;
};

GbaFinds gbaSearch(GbaMachine& machine, const std::function<bool()>& more, const std::function<void(const std::string&)>& say);
void gbaMeasure(GbaMachine& machine, const GbaRecipe& recipe, GbaSong& song, const std::function<bool()>& more, std::vector<uint8_t>* there = nullptr);
// Leaves the machine where the song begins; it goes on as it is run. (there: the game at the recipe's moment, as it was
// left by an earlier call; it is filled in when it is empty.)
bool gbaBegin(GbaMachine& machine, const GbaRecipe& recipe, uint32_t number, std::vector<uint8_t>* there = nullptr);


// A song that is playing: the machine goes on as more is asked for.
struct GbaSongPlayer {
  explicit GbaSongPlayer(std::shared_ptr<const std::vector<uint8_t>> rom) : machine(std::move(rom)) {}
  GbaMachine machine;
  std::shared_ptr<std::vector<uint8_t>> pages;  // what the machine marks, when someone wants to know
  double seconds = 0, loop = -1;
};

} // namespace gamemusic
