// PICO-8 carts (pico8.cpp): a picture that carries the cart in the lowest bits of its colours, or a text file. Its songs
// are up to 64 patterns of four sound effects each, played by the console itself, so the reader plays them the same way.
#pragma once

#include "../packs/packs.h"

namespace gamemusic {

struct PicoSong {
  int pattern = 0;            // the one it begins with
  double seconds = 0, loop = -1;  // until it begins again or ends; where it goes on from (-1: it ends)
  int notes = 0;              // different ones
};

// "rom.p8": the cart's first 0x4300 bytes of memory (pictures, map, songs, sounds), then its program as text.
std::unique_ptr<Container> openPico(const std::shared_ptr<Source>& image);
std::vector<PicoSong> picoSongs(Source& cart);
// Who made it, as its program's first lines say ("-- by somebody"); empty when they do not.
std::string picoAuthor(Source& cart);
std::unique_ptr<PackPlayer> openPicoSong(const std::shared_ptr<Source>& cart, int pattern, bool forever);
inline bool picoCart(const std::string& path) { return path == "rom.p8"; }

} // namespace gamemusic
