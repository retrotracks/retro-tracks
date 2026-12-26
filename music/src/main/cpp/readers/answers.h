// The finished song lists of games that were scanned before: whoever scans such a game again only has to recognise it.
//
// tools/soundtracks/answers.py collects them on the PC (music/solutions/answers/) and packs them into answers.bin, which
// is built into the reader as it is and only read where a game's list lies.
#pragma once

#include "readers.h"

namespace gamemusic {

// A track as one line, its values apart by tabs: what the app is given, and what is kept.
std::string trackLine(const Track& track);
bool trackFrom(const std::string& line, Track& track);

// The list of the game with this print. False: it is not among them. (An empty list: it is, and nothing is in the game.)
bool answerFor(const std::string& print, std::vector<Track>* tracks);
inline bool answerFor(const std::string& print, std::vector<Track>& tracks) { return answerFor(print, &tracks); }
int answerCount();
// A short number for the list of that game, another one when the list changes; 0 when there is none. (Nothing is unpacked.)
uint32_t answerSign(const std::string& print);
// Lists that lie in memory (a newer database than the one built in) instead of those. They have to stay there.
bool useAnswerLists(const uint8_t* at, size_t size);

} // namespace gamemusic
