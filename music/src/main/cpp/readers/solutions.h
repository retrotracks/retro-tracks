// The database of games whose music was found before: how, and exactly where. A game that is in it is not searched again.
//
// Its source is music/solutions/games.txt (one line a game, see there); tools/soundtracks/solutions.py turns that into
// solutions_data.cpp, so that every app built from this reader carries it.
#pragma once

#include "identity.h"
#include "readers.h"

namespace gamemusic {

// Counted up whenever this reader learns to find more: games that gave little before are then searched again.
constexpr int kReader = 4, kReaderLately = 5, kReaderNewest = 8, kReaderLast = 9;
constexpr const char* kLately = " ps2 nds gb gbc nes snes gba n3ds gc n64 psx ";  // the consoles whose reader learned something lately (N64 searched again at 7)
constexpr const char* kNewest = " wii saturn n64 ";  // and last of all (N64: plain and packed MIDI files, every Banjo-Tooie, Yoshi Story (Japan), small homebrew; Saturn: songs for Sega's sound driver, played by it; Wii: Vicious Engine's bare .mus / .str, Blitz Games' .rev archives; at 7: songs as .dspl + .dspr, Terminal Reality's POD4/POD5 archives)
// N64: packed songs and banks (deflate, RNC, LZSS, Nintendo's own), Midway's system, the older sample tables, each
// game's own rate, Turok, Beetle Adventure Racing, Pokemon Stadium 2.
// GameCube: Factor 5's MusyX songs (gamemusic/musyx.h), also in the Nintendo 64's cartridges.
// Saturn: every song of a bank, more tone banks. Dreamcast: streams without a header. 32X: new.
constexpr const char* kLast = " n64 saturn dreamcast 32x gc ";
inline int readerFor(const std::string& console) {
  if (std::string(kLast).find(" " + console + " ") != std::string::npos) return kReaderLast;
  if (std::string(kNewest).find(" " + console + " ") != std::string::npos) return kReaderNewest;
  return std::string(kLately).find(" " + console + " ") != std::string::npos ? kReaderLately : kReader;
}
constexpr int kLittle = 5;  // "little"

struct Solution {
  std::string print;    // what the game is known by: a number made from its list of files
  std::string console, serial, title;
  bool kin = false;     // another release of the same game: the ways are tried, and searched after all when they give too little
  int music = 0, sounds = 0;
  // Where, one way each:
  //   "engine <name>"                         the game's own list is read (readers/ps2.cpp knows the name)
  //   "scores"                                songs kept as notes, in files of their own
  //   "dos"                                   a DOS game: its files are looked through for songs (readers/dos.cpp)
  //   "n64 <way>:songs=…,bank=…"              notes and instruments in an N64 cartridge (gamemusic/n64_music.h, n64Found)
  //   "notes <file>:<kind><n>~<song>~<bank>…,…"  songs kept as notes, found lying there; each as in its virtual name
  //   "files <folder>/*.<kind>"               files vgmstream or a sequence player reads
  //   "carved <file>:<offset>-<size>.<kind>,…"  sound files lying unlisted inside a bigger one
  //   "raw <file>:<shape>:<offset>+<size>,…"  sound without a header; shape as in rawName, offsets in hexadecimal
  //   "heads <file>:<offset>,…"               Koei's songs, where the head of each lies (readers/ps2.cpp)
  std::vector<std::string> where;
  std::string note;
};

// What is known of this game, null when nothing is.
const Solution* solutionFor(Container& container);
// The print the database knows this game by: its own (gamePrint), or, for a cartridge whose file has another head in front of
// the same game (NES files above all), that of the file we scanned.
std::string knownPrint(Container& container);
// Is this very release in the database, with music? Then it is only ever read from there: no scan writes it anew.
bool hasMusicThere(Container& container);
// Lists its tracks from that. False: they are not where the database says.
// The path of a game inside the game that a way of its recipe names ("game <path>"); empty: another way.
std::string innerWay(const std::string& way);
bool followSolution(Container& container, const Solution& solution, std::vector<Track>& tracks);
// The files a "carved" way names.
std::vector<std::string> solutionFiles(const std::string& way);
// Is this one of its "files"?
bool solutionWants(const Solution& solution, const std::string& path);

// How its music is stored: "CRI ADX 4-bit ADPCM, 24000 Hz, 2 ch: 84 songs; …", the most used first.
std::string solutionFormats(const std::vector<Track>& tracks);
// The line for the database, from what a full search found. `engine`: the list of the game's own that was read.
std::string solutionLine(Container& container, const std::vector<Track>& tracks, const std::string& engine);

// Off while the database itself is being made, and when a game is to be searched whatever is known.
void useSolutions(bool on);
// Look through the big data files even when a few songs were found without it (what the tool that learns games uses).
void searchDeeply(bool on);
bool searchingDeeply();
bool usingSolutions();

// More lines, found by this copy of the app or given by someone else. Lines that make no sense are left out: `taken` gets
// the others, each once. Returns how many games they tell something new about.
int addSolutions(const std::string& text, std::vector<std::string>* taken = nullptr, bool anyway = false);
void forgetSolutions();
// Songs that listeners moved between music and sounds by hand: they are right for everyone's copy of the game. A line of
// the same database: "@move", print, console, name, m, j or s, seconds, title, file, subsong. Those of the game's own print,
// then those of the release it was recognised by. (x, never from a listener: not listed at all.)
struct Moved {
  bool music = true;
  double seconds = 0;
  std::string title, file;
  int subsong = 0;
  bool jingle = false, gone = false;
};
std::vector<Moved> movedIn(Container& container);
std::vector<Moved> movedOf(const std::string& print);  // (without the game at hand: its own print's only)
// Real names of the songs of the game with this print, found on the web once: "seconds<tab>the reader's name<tab>the real
// name" and a line end for each.
std::string knownNames(const std::string& print);
// Which game this is, for lists that show a game once: print, family, region, version, whether this very release is known
// (1; 2: as a hack or a pirate copy), whether another release of the game is (1), the game's title there.
std::string releaseLine(Container& container);
// The last three of these for a game looked through before, by its print and family (a newer database may know it now).
std::string releaseOf(const std::string& print, const std::string& family);
// The database in use: the one built in, or a newer one from a file (tools/soundtracks/release.py makes it, the app fetches
// it). `needs`: the ways of reading it speaks of; one that needs more than this reader's kWays is not taken.
constexpr int kWays = 8;  // (3: 32X cartridges, Saturn songs with more than one tone bank, Dreamcast streams; 4: Banjo-Kazooie's places, Dreamcast songs as notes, Saturn drivers inside other files, DOS games, N64 songs kept as recordings, NES songs asked for through a place in memory; 5: the notes of tri-Ace, Legend of Dragoon and the smds / wds discs, Super Nintendo sets chosen by two bytes;
// 6: Disk System disks with a drive that turns them over, songs that lie only in a disk's files, Sega CD streams and films in more forms;
// 7: ten more consoles, Dreamcast songs found inside bundles, Crystal Dynamics' songs, Square's and Koei's loops as the games have them;
// 8: games inside a game ("/@game~"), a Wii disc's Virtual Console parts, the Commodore 64 and Amiga played on, games nobody presses a button in,
// Arduboy, many more kinds of GameCube and Wii song files)
struct DatabaseInfo { int version = 0, games = 0, music = 0, songs = 0, names = 0; };
DatabaseInfo databaseInfo();
bool useDatabase(const std::string& path);
// How many games are known: in this build, and added.
void countSolutions(int& built, int& added);

} // namespace gamemusic
