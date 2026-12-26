// Which game is this? Read from the disc or cartridge itself, never from the name of its file.
#pragma once

#include "readers.h"

namespace gamemusic {

struct GameIdentity {
  std::string print;    // made from its list of files: the same for every copy of one release, whatever it is packed in
  std::string family;   // shared by the same game's releases in other regions, and by its revisions; empty when it can't be told
  std::string console;  // "ps2", "n64" …; empty when the game does not say
  std::string serial;   // SLUS-21007, NBKE …
  std::string region;   // USA, Europe, Japan …
  std::string version;  // 1.00
  std::string ids;      // numbers other lists know it by, name=value;…: sha1 (Redump), crc32 (No-Intro), chd
};

std::string gamePrint(Container& container);
GameIdentity gameIdentity(Container& container);

} // namespace gamemusic
