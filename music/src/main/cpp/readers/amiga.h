// Amiga games: disks (.adf, .adz, .ipf) and archives (.lha) as a list of files; their songs are found as in a DOS game's files (dos.cpp).
#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "readers.h"

namespace gamemusic {

// `others`: the game's other disks. They only serve kMachine, a file beside the disk's own: all of them for a small Amiga, which
// plays a game whose songs no reader finds (chips/amiga500.cpp).
using AmigaDisks = std::vector<std::pair<std::string, std::shared_ptr<Source>>>;
std::unique_ptr<Container> openAmiga(const std::shared_ptr<Source>& image, const std::string& kind, const AmigaDisks& others = {});
constexpr const char* kAmigaMachine = "rom.adf";
// The Amiga's CD consoles (CD32, CDTV): beside the CD's own music, songs as on the disks. The disc's list of files stays as
// it is; a song's file is "&&amiga/<file on the disc>", unpacked, or two of them joined.
constexpr const char* kAmigaCd = "&&amiga/";
bool amigaCd(const Container& disc);
void amigaCdFiles(Container& disc, const std::function<bool(const std::string& name, const std::vector<uint8_t>& bytes)>& each);
std::vector<uint8_t> amigaCdFile(Container& disc, const std::string& path);
// An Atari Jaguar's cartridge, looked through in the same way.
std::unique_ptr<Container> openJaguar(const std::shared_ptr<Source>& image, const std::string& kind);
// A game's disks in one zip: by name.
bool amigaDisk(const std::string& name);
std::unique_ptr<Container> openAmigaDisks(const std::vector<std::pair<std::string, std::shared_ptr<Source>>>& disks);

} // namespace gamemusic
