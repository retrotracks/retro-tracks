// Arcade games as the emulators take them: a zip with every chip of the board as a file of its own. Of those the sound
// processor's program and its samples are put together into one image (chips/board.h), which chips.cpp then asks for songs.
#pragma once

#include "../chips/watch.h"
#include "readers.h"

namespace gamemusic {

// nullptr: no set of a board that is known here. Its one file is "neogeo.brd" (or another board's name).
std::unique_ptr<Container> openBoard(const std::shared_ptr<Source>& image, const std::vector<ZipEntry>& entries, const std::string& path);
inline bool boardFile(const std::string& path) { return path.size() > 4 && path.compare(path.size() - 4, 4, ".brd") == 0; }
const char* boardCodec(const std::string& file);

} // namespace gamemusic
