// Which songs a Super Nintendo game has, and how to ask it for each of them.
// The game is run by itself for a while and everything it tells the sound chip is written down. Then, at the moments
// after which something new was heard, the function that told it is called with other numbers in its registers and in
// the places of memory it reads: the one where every number brings another tune is where the number of the song stands.
#pragma once

#include "snes.h"

namespace gamemusic {

struct SnesRecipe {
  uint16_t fill = 0x55;       // what memory holds when the console is switched on
  uint64_t at = 0;            // the moment: the start of a function
  uint32_t which = 0;         // where the number goes (SnesMachine::argument)
  uint32_t most = 10000;      // thousandths of a second the function may take
  int after = 0;              // pictures the game goes on for before the sound chip is left alone
  int bank = -1;              // what another function is asked for first (it brings the song's sounds), -1 = nothing
  uint64_t bankAt = 0;
  uint32_t bankWhich = 0;
  // How loud: some games begin a song at volume 0 and turn it up later. Where that volume is told, and what to say there.
  uint32_t with = 0;
  int loud = -1;              // -1 = nothing
};

struct SnesSong {
  int number = 0;
  int before = -1;            // what is asked for before it, so that it begins
  bool music = false, notes = false;
  double seconds = 0, loop = -1;
  uint64_t print = 0;
  std::vector<uint32_t> tones;  // what is heard in one round, in order of height
  bool same(const SnesSong& other) const;  // the same music, perhaps begun at another place
};

struct SnesFinds {
  std::vector<SnesRecipe> recipes;
  std::vector<std::vector<SnesSong>> songs;
};

struct SnesSign;
// `signs` (only for the tool that makes the database): functions known from other games; only what they lead to is looked at.
SnesFinds snesSearch(SnesMachine& machine, const std::function<bool()>& more, const std::function<void(const std::string&)>& say, const std::function<bool()>& still = nullptr, const std::vector<SnesSign>* signs = nullptr);
void snesMeasure(SnesMachine& machine, const SnesRecipe& recipe, SnesSong& song, const std::function<bool()>& more);
// How many pictures the game went on sending to the sound chip after it was asked for this song (0: none; -1: it did not come back).
// `cut`: how many seconds of its beginning would be missing if one waited until the game's function is back.
int snesWaits(SnesMachine& machine, const SnesRecipe& recipe, const SnesSong& song, double& cut);
std::vector<uint8_t> snesSong(SnesMachine& machine, const SnesRecipe& recipe, const SnesSong& song, double seconds, double fade, const std::string& name, const std::string& game);

} // namespace gamemusic
